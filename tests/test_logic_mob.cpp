// The mobs' path finder (world/mob_path.cpp) on a flat world of stone with walls and steps built on it, and the species table.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/mob.hpp"
#include "test_logic.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>

namespace {

using namespace falcon;

// Chunks -2..2 of stone below y = 0 (the ground is the blocks at y = -1; a mob stands in the cells at y = 0).
Level flatWorld(Block stone) {
    Level level;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(stone);  // y -64 to -1
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

bool pathTouches(const std::vector<std::array<int, 3>>& path, int x, int y, int z) {
    return std::any_of(path.begin(), path.end(), [&](const std::array<int, 3>& c) { return c[0] == x && c[1] == y && c[2] == z; });
}

}  // namespace

void testMobPath() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;

    // Open ground: straight along.
    {
        Level level = flatWorld(*stone);
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 300, false);
        LCHECK(!path.empty());
        LCHECK(path.size() >= 5);
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2]) <= 1);
        for (const auto& c : path) LCHECK(c[1] == 0);
    }
    // A wall two blocks high across the way: it goes round the end of it, and never through.
    {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 1; ++y) level.setBlock(3, y, z, *stone);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 800, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2]) <= 1);
        LCHECK(std::any_of(path.begin(), path.end(), [](const std::array<int, 3>& c) { return std::abs(c[2]) > 4; }));
        for (const auto& c : path) LCHECK(!(c[0] == 3 && std::abs(c[2]) <= 4 && c[1] <= 1));
    }
    // A step of one block: it climbs it.
    {
        Level level = flatWorld(*stone);
        for (int z = -6; z <= 6; ++z) {
            for (int x = 3; x <= 8; ++x) level.setBlock(x, 0, z, *stone);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 1, 0}, 0.6f, 1.8f, 300, false);
        LCHECK(!path.empty());
        LCHECK(pathTouches(path, 3, 1, 0) || std::any_of(path.begin(), path.end(), [](const std::array<int, 3>& c) { return c[1] == 1; }));
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && path.back()[1] == 1);
    }
    // A step of two blocks cannot be climbed: the path stops where it can go no further.
    {
        Level level = flatWorld(*stone);
        for (int z = -32; z <= 47; ++z) {  // (all across: no way round it)
            for (int x = 3; x <= 8; ++x) {
                for (int y = 0; y <= 1; ++y) level.setBlock(x, y, z, *stone);
            }
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 2, 0}, 0.6f, 1.8f, 600, false);
        for (const auto& c : path) LCHECK(c[0] < 3);
    }
    // Already there: nothing to walk.
    {
        Level level = flatWorld(*stone);
        const auto path = findMobPath(level, {0, 0, 0}, {0, 0, 0}, 0.6f, 1.8f, 100, false);
        LCHECK(path.empty());
    }
    // The species table: the ones the game spawns have the game's health.
    const MobSpecies* zombie = mobSpecies("zombie");
    const MobSpecies* dragon = mobSpecies("ender_dragon");
    LCHECK(zombie != nullptr && zombie->health == 20.0f && zombie->attack == 3.0f);
    LCHECK(dragon != nullptr && dragon->health == 200.0f);
    LCHECK(mobSpecies("pig") != nullptr && mobSpecies("pig")->kind == MobKind::Passive);
    LCHECK(mobSpecies("not_a_mob") == nullptr);
}

// How fast a mob walks and how far a blow throws it, measured on flat stone tick by tick against what the game does. A walking mob speeds itself up by its speed attribute times its own
// forward input (Mob.setSpeed makes that the attribute too, times 0.98): a zombie (0.23) gets 0.23 * 0.23 * 0.98 = 0.052 a tick, and the ground's 0.546 a tick holds it back, which
// ends at 0.114 blocks a tick: 2.3 blocks a second. A blow throws a mob 0.4 a tick from rest (LivingEntity.knockback), which the air (0.91 a tick) takes down slowly.
void testMobMovement() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    const auto makeTick = [&](const Level& level) {
        MobTick in;
        in.level = &level;
        in.player = {20.5, 0.0, 0.5};
        in.playerEyeY = 1.62;
        in.playerTargetable = true;
        in.difficulty = 2;
        in.dayTime = 18000;
        in.daylightBurns = false;
        in.spawnMobs = false;
        in.spawnMonsters = false;
        return in;
    };
    // A zombie after the player: its speed once it has got going.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        LCHECK(zombie != nullptr);
        if (zombie == nullptr) return;
        const int id = zombie->id;
        const MobTick in = makeTick(level);
        double at40 = 0.0, at100 = 0.0;
        for (int t = 1; t <= 100; ++t) {
            mobs.tick(in);
            if (t == 20) at40 = mobs.find(id)->x;
            if (t == 80) at100 = mobs.find(id)->x;
        }
        const double perSecond = (at100 - at40) / 3.0;  // (60 ticks)
        std::printf("  a zombie chasing: %.2f blocks a second\n", perSecond);
        LCHECK(perSecond > 2.0 && perSecond < 2.6);
    }
    // A villager on its rounds: the speed modifier of VillageBoundRandomStroll is 0.5 (VillagerGoalPackages passes 0.5 to every package), so with the movement speed of 0.5 its
    // pushing speed is (0.5 * 0.5) squared times 0.98 = 0.061 a tick, and with the ground's 0.546 holding it back that is 0.135 blocks a tick: 2.7 blocks a second.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* villager = mobs.spawn("villager", 0.5, 0.0, 8.5, true);
        LCHECK(villager != nullptr);
        if (villager == nullptr) return;
        const int id = villager->id;
        villager->path.clear();
        for (int x = 1; x <= 40; ++x) villager->path.push_back({x, 0, 8});  // (a stroll straight along +x, the test's own: no randomness in where it goes)
        villager->pathIndex = 0;
        villager->pathGoal = {40, 0, 8};
        villager->navSpeed = 0.5f;  // (as moveTo(path, 0.5) would have set: PathNavigation.tick steers at the stored speedModifier)
        MobTick in = makeTick(level);
        in.player = {60.5, 0.0, 8.5};
        in.dayTime = 6000;
        double at15 = 0.0, at45 = 0.0;
        for (int t = 1; t <= 45; ++t) {
            mobs.tick(in);
            if (t == 15) at15 = mobs.find(id)->x;
            if (t == 45) at45 = mobs.find(id)->x;
        }
        const double perSecond = (at45 - at15) / 1.5;  // (30 ticks)
        std::printf("  a villager on its rounds: %.2f blocks a second (move modifier %.2f)\n", perSecond, static_cast<double>(mobs.find(id)->moveSpeed));
        LCHECK(perSecond > 2.45 && perSecond < 2.95);
    }
    // A villager that was hurt: it runs at the panic package's 0.5 * 1.5 = 0.75, which is (0.5 * 0.75) squared times 0.98 a tick: 0.138, and 0.304 blocks a tick once the
    // ground's 0.546 holds it back: 6.1 blocks a second (a little more than a sprinting player's 5.6, as the game's villagers do).
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* villager = mobs.spawn("villager", 8.5, 0.0, 8.5, true);
        LCHECK(villager != nullptr);
        if (villager == nullptr) return;
        const int id = villager->id;
        MobTick in = makeTick(level);
        in.player = {60.5, 0.0, 8.5};
        in.dayTime = 6000;
        for (int t = 0; t < 5; ++t) mobs.tick(in);
        LCHECK(mobs.hurt(id, 1.0f, 8.5, 8.5, 0.0f, true));
        for (int t = 0; t < 10; ++t) mobs.tick(in);  // (the panic path is made and it gets going)
        double gone = 0.0;
        double px = mobs.find(id)->x, pz = mobs.find(id)->z;
        for (int t = 0; t < 20; ++t) {
            mobs.tick(in);
            const double x = mobs.find(id)->x, z = mobs.find(id)->z;
            gone += std::sqrt((x - px) * (x - px) + (z - pz) * (z - pz));
            px = x;
            pz = z;
        }
        std::printf("  a hurt villager running: %.2f blocks a second (move modifier %.2f)\n", gone, static_cast<double>(mobs.find(id)->moveSpeed));
        LCHECK(gone > 5.2 && gone < 6.6);  // (corners of its random get-away cost a little of the straight-line 6.1)
    }
    // A blow on a pig standing still, from the west: it goes east, a metre or so in the first half second.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig == nullptr) return;
        const int id = pig->id;
        MobTick in = makeTick(level);
        in.player = {-3.0, 0.0, 0.5};
        for (int t = 0; t < 5; ++t) mobs.tick(in);  // (it lands and settles)
        const double before = mobs.find(id)->x;
        LCHECK(mobs.hurt(id, 1.0f, -3.0, 0.5, 0.4f, true));
        double at10 = 0.0, at30 = 0.0, fastest = 0.0;
        for (int t = 1; t <= 30; ++t) {
            mobs.tick(in);
            fastest = std::max(fastest, std::abs(mobs.find(id)->x - mobs.find(id)->xo));
            if (t == 10) at10 = mobs.find(id)->x - before;
            if (t == 30) at30 = mobs.find(id)->x - before;
        }
        std::printf("  a pig hit: %.2f blocks away after 10 ticks, %.2f after 30 (fastest tick %.2f blocks)\n", at10, at30, fastest);
        LCHECK(at10 > 1.0 && at10 < 3.0);  // (after that it runs off the way it chooses, in panic: no more to say about where it is)
        LCHECK(fastest < 0.6);
    }
}

// A land animal whose eyes are under the surface paddles up (FloatGoal) and comes to rest at the top of the water, bobbing there, instead of walking about the bottom of
// the pool: the cow the user found strolling the sea floor.
void testMobFloats() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto water = blockRegistry().find("water");
    LCHECK(stone.has_value() && water.has_value());
    if (!stone || !water) return;
    Level level = flatWorld(*stone);
    for (int x = -6; x <= 6; ++x) {  // a tank three blocks deep over the ground at y = -1: its surface is y = 3, and its stone rim is a block higher
        for (int z = -6; z <= 6; ++z) {
            for (int y = 0; y <= 2; ++y) level.setBlock(x, y, z, *water);
        }
    }
    for (int side = -7; side <= 7; ++side) {
        for (int y = 0; y <= 3; ++y) {
            level.setBlock(side, y, -7, *stone);
            level.setBlock(side, y, 7, *stone);
            level.setBlock(-7, y, side, *stone);
            level.setBlock(7, y, side, *stone);
        }
    }
    MobsHost host;
    Mobs mobs(host, 11);
    Mob* cow = mobs.spawn("cow", 0.5, 0.0, 0.5, true);
    LCHECK(cow != nullptr);
    if (cow == nullptr) return;
    const int id = cow->id;
    MobTick in;
    in.level = &level;
    in.player = {60.0, 0.0, 0.5};  // (far off: there is nothing to walk to)
    in.playerTargetable = false;
    in.difficulty = 0;
    in.dayTime = 6000;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    for (int t = 0; t < 200; ++t) mobs.tick(in);
    const double after = mobs.find(id)->y;
    // FloatGoal paddles until the eyes are out of the water, not until the whole animal is: a cow is 1.4 tall, its eyes ~1.2 up, so it settles just under 1.8 of a pool that
    // is three deep. On the bottom it would still be at 0.
    std::printf("  a cow in a pool three deep: y = %.2f after 10 s\n", after);
    LCHECK(after > 1.6);
    for (int t = 0; t < 100; ++t) mobs.tick(in);
    std::printf("  and after another 5 s: y = %.2f\n", mobs.find(id)->y);
    LCHECK(mobs.find(id)->y > 1.6);  // (it stays up there, bobbing)
}

// ---------------------------------------------------------------------------------------------------------------
// The rules of the natural spawner (world/mob_spawn.cpp) and of despawning, on a flat world whose light the test decides.

namespace {

// `radius` chunks around the origin, ground `ground` up to y = -1, its top layer `top` (a mob stands in the cells at y = 0).
Level groundWorld(Block ground, Block top, int radius) {
    Level level;
    for (int cz = -radius; cz <= radius; ++cz) {
        for (int cx = -radius; cx <= radius; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 3; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(ground);
            if (top == ground) {
                chunk->sections[3] = uniformSection(ground);
            } else {
                SectionBuilder builder;
                builder.fill(ground);
                builder.fillLayers(15, 16, top);  // (a section's top layer is y = -1)
                chunk->sections[3] = builder.build();
            }
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

// What the world tells a mob: the same light everywhere (`sky`, `block`), and a surface at y = -1.
MobsHost lightHost(int sky, int block) {
    MobsHost host;
    host.surfaceY = [](int, int) { return -1; };
    host.light = [sky, block](int, int, int, int& s, int& b) {
        s = sky;
        b = block;
    };
    return host;
}

MobTick standingTick(const Level& level, bool monsters) {
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dayTime = 18000;  // the middle of the night
    in.darkSteps = 11.0f;
    in.spawnMobs = true;
    in.spawnMonsters = monsters;
    in.daylightBurns = false;
    in.renderDistance = 12;
    return in;
}

}  // namespace

// NaturalSpawner: monsters in the dark and never in the light, and no more than the cap the spawnable chunks allow (70 to a 17x17 area, so 70 * 25 / 289 = 6 for the five by
// five chunks here); animals in daylight on grass, one pass in four hundred ticks, capped at ten to an area.
void testMobSpawning() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto grass = blockRegistry().find("grass_block");
    LCHECK(stone.has_value() && grass.has_value());
    if (!stone || !grass) return;
    // A dark night: monsters come, and stop coming at the cap.
    {
        Level level = groundWorld(*stone, *stone, 2);
        Mobs mobs(lightHost(0, 0), 4242);
        const MobTick in = standingTick(level, true);
        int most = 0;
        for (int t = 0; t < 1200; ++t) {
            mobs.tick(in);
            most = std::max(most, mobs.count(MobKind::Hostile));
        }
        std::printf("  a dark night over 25 chunks: %d monsters at most (the cap is 6, a pack can overshoot it)\n", most);
        LCHECK(most >= 4);
        LCHECK(most <= 6 + 3);
    }
    // Noon with the sky at 15: none at all (Monster.isDarkEnoughToSpawn: the sky light has to be under what the night leaves).
    {
        Level level = groundWorld(*stone, *stone, 2);
        Mobs mobs(lightHost(15, 0), 4242);
        MobTick in = standingTick(level, true);
        in.darkSteps = 0.0f;
        in.dayTime = 6000;
        for (int t = 0; t < 1200; ++t) mobs.tick(in);
        LCHECK(mobs.count(MobKind::Hostile) == 0);
    }
    // A torch: block light 1 is one too many.
    {
        Level level = groundWorld(*stone, *stone, 2);
        Mobs mobs(lightHost(0, 1), 4242);
        const MobTick in = standingTick(level, true);
        for (int t = 0; t < 1200; ++t) mobs.tick(in);
        LCHECK(mobs.count(MobKind::Hostile) == 0);
    }
    // Animals: the slow pass brings a few in, and the animal cap holds them (10 to a 17x17 area).
    {
        Level level = groundWorld(*stone, *grass, 8);
        Mobs mobs(lightHost(15, 0), 99);
        MobTick in = standingTick(level, false);
        in.darkSteps = 0.0f;
        in.dayTime = 6000;
        int most = 0;
        for (int t = 0; t < 8000; ++t) {
            mobs.tick(in);
            most = std::max(most, mobs.count(MobKind::Passive));
        }
        std::printf("  a day over 289 chunks of grass: %d animals at most (the cap is 10, a herd can overshoot it)\n", most);
        LCHECK(most >= 1);
        LCHECK(most <= 10 + 3);
    }
}

// Mob.checkDespawn: beyond 128 blocks a monster is gone at once; between 32 and 128 it stays while its no-action count is under 600, and after that one tick in 800 sends it away.
void testMobDespawn() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    const Level level = flatWorld(*stone);
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = false;  // (nothing to hunt: it does not come looking for the player)
    in.difficulty = 2;
    in.dayTime = 18000;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    in.darkSteps = 11.0f;
    {  // 200 blocks off: gone on the next tick
        Mobs mobs(lightHost(0, 0), 77);
        Mob* far = mobs.spawn("zombie", 200.5, 0.0, 0.5, false);
        LCHECK(far != nullptr);
        if (far == nullptr) return;
        const int id = far->id;
        mobs.tick(in);
        std::printf("  a zombie 200 blocks off: %s\n", mobs.find(id) == nullptr ? "gone" : "still there");
        LCHECK(mobs.find(id) == nullptr);
    }
    {  // 100 blocks off: it waits out its 600 ticks, then the 1-in-800 rule takes it
        Mobs mobs(lightHost(0, 0), 77);
        Mob* away = mobs.spawn("zombie", 100.5, 0.0, 0.5, false);
        LCHECK(away != nullptr);
        if (away == nullptr) return;
        const int id = away->id;
        for (int t = 0; t < 600; ++t) mobs.tick(in);
        LCHECK(mobs.find(id) != nullptr);
        int gone = -1;
        for (int t = 600; t < 12000 && gone < 0; ++t) {
            mobs.tick(in);
            if (mobs.find(id) == nullptr) gone = t;
        }
        std::printf("  a zombie 100 blocks off went away on tick %d\n", gone);
        LCHECK(gone > 0);
    }
    {  // a named (persistent) one never goes
        Mobs mobs(lightHost(0, 0), 77);
        Mob* named = mobs.spawn("zombie", 100.5, 0.0, 0.5, true);
        LCHECK(named != nullptr);
        if (named == nullptr) return;
        const int id = named->id;
        for (int t = 0; t < 3000; ++t) mobs.tick(in);
        LCHECK(mobs.find(id) != nullptr);
    }
}

// What the path finder keeps out of: lava and fire (a walk through them is never worth it), water when there is dry ground, a corner with a block in it, and no more than four
// blocks of a drop. Plus the one way it is better than it was: it walks diagonally where both cells beside the diagonal are open.
void testMobPathRules() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto water = blockRegistry().find("water");
    const auto lava = blockRegistry().find("lava");
    LCHECK(stone.has_value() && water.has_value() && lava.has_value());
    if (!stone || !water || !lava) return;
    // A diagonal where the ground is open: the path cuts across it.
    {
        Level level = flatWorld(*stone);
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 4}, 0.6f, 1.8f, 300, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2] - 4) <= 1);
        int diagonals = 0;
        std::array<int, 3> prev = {0, 0, 0};
        for (const auto& c : path) {
            if (c[0] != prev[0] && c[2] != prev[2]) ++diagonals;
            prev = c;
        }
        LCHECK(diagonals > 0);
    }
    // Never through a corner: every diagonal step of the path has both cells beside it open.
    {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 1; ++y) level.setBlock(3, y, z, *stone);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 3}, 0.6f, 1.8f, 800, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2] - 3) <= 1);
        std::array<int, 3> prev = {0, 0, 0};
        for (const auto& c : path) {
            const int ddx = c[0] - prev[0], ddz = c[2] - prev[2];
            if (ddx != 0 && ddz != 0 && c[1] == prev[1]) {
                LCHECK(!mobBlocks(level.block(prev[0] + ddx, prev[1], prev[2])));
                LCHECK(!mobBlocks(level.block(prev[0], prev[1], prev[2] + ddz)));
            }
            prev = c;
        }
    }
    // A pool of lava across the way: it goes round it, never through it.
    {
        Level level = flatWorld(*stone);
        for (int z = -6; z <= 6; ++z) {
            for (int x = 3; x <= 5; ++x) level.setBlock(x, 0, z, *lava);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 900, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 8) <= 1);
        for (const auto& c : path) LCHECK(!mobHazard(level.block(c[0], c[1], c[2])));  // (mobHazard: lava, fire, magma, cactus and the like)
    }
    // Shallow water: a mob swims only when there is no dry way round it (PathFinder's malus: eight a cell of water).
    {
        Level level = flatWorld(*stone);
        for (int z = -3; z <= 3; ++z) {
            for (int x = 3; x <= 6; ++x) level.setBlock(x, 0, z, *water);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {10, 0, 0}, 0.6f, 1.8f, 1200, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 10) <= 1);
        int wet = 0;
        for (const auto& c : path) {
            if (blockRegistry().state(level.block(c[0], c[1], c[2])).has(kStateWater)) ++wet;
        }
        std::printf("  a pool four wide between it and the goal: %d wet cells in the path\n", wet);
        LCHECK(wet == 0);
    }
    // Three blocks down a cliff: a mob without a target drops three (Mob.getMaxFallDistance = floor(0 + 3)).
    {
        Level level = flatWorld(*stone);
        for (int x = 3; x <= 12; ++x) {
            for (int z = -6; z <= 6; ++z) {
                for (int y = -3; y <= -1; ++y) level.setBlock(x, y, z, Block::Air);
            }
        }
        const auto path = findMobPath(level, {0, 0, 0}, {8, -3, 0}, 0.6f, 1.8f, 900, false);
        LCHECK(!path.empty());
        std::printf("  down a cliff of three: the path ends at y = %d\n", path.empty() ? 99 : path.back()[1]);
        LCHECK(!path.empty() && path.back()[1] == -3);
    }
}

// Path-finding rules taken from the game's WalkNodeEvaluator: blocks that stop a mob without being full cubes (doors, fence gates, fences, leaves), and the penalty of walking on
// a burning block. The vanilla options (opening wooden doors, floating through water) come with the rest of the test below.
void testMobPathVanilla() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const BlockRegistry& reg = blockRegistry();
    const auto stone = reg.find("stone");
    const auto door = reg.find("oak_door");
    const auto ironDoor = reg.find("iron_door");
    const auto gate = reg.find("oak_fence_gate");
    const auto fence = reg.find("oak_fence");
    const auto leaves = reg.find("dark_oak_leaves");
    const auto magma = reg.find("magma_block");
    LCHECK(stone.has_value() && door.has_value() && ironDoor.has_value() && gate.has_value() && fence.has_value() && leaves.has_value() && magma.has_value());
    if (!stone || !door || !ironDoor || !gate || !fence || !leaves || !magma) return;

    // A wall across x = 3 from z = -4 to 4, with a doorway at z = 0 unless `blocker` fills it (the door goes in both halves of the doorway).
    const auto wallWithDoorway = [&](Block blocker, Block upper) {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 1; ++y) {
                if (z == 0) {
                    level.setBlock(3, y, z, y == 0 ? blocker : upper);
                } else {
                    level.setBlock(3, y, z, *stone);
                }
            }
        }
        return level;
    };
    // A closed wooden door without the option to open doors: no way through.
    {
        Level level = wallWithDoorway(*door, reg.with(*door, "half", "upper"));
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false);
        for (const auto& c : path) LCHECK(!(c[0] == 3 && c[2] == 0));
    }
    // An iron door, a fence and a closed fence gate: the pathway is blocked.
    {
        Level level = wallWithDoorway(*ironDoor, reg.with(*ironDoor, "half", "upper"));
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false);
        for (const auto& c : path) LCHECK(!(c[0] == 3 && c[2] == 0));
    }
    {
        Level level = wallWithDoorway(*fence, *fence);
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false);
        for (const auto& c : path) LCHECK(!(c[0] == 3 && c[2] == 0));
    }
    {
        Level level = wallWithDoorway(*gate, reg.with(*gate, "open", "true"));
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false);
        LCHECK(!path.empty());
        for (const auto& c : path) LCHECK(!(c[0] == 3 && c[2] == 0));  // (the lower gate is closed: cannot walk through it even with a fence gate above)
    }
    // Leaves without a full cube still stop a mob.
    {
        Level level = wallWithDoorway(*leaves, *leaves);
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false);
        for (const auto& c : path) LCHECK(!(c[0] == 3 && c[2] == 0));
    }
    // Magma under the feet is a burning block (DAMAGE_FIRE, 16): the detour round the strip is cheaper than walking over it.
    {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int x = 3; x <= 4; ++x) level.setBlock(x, -1, z, *magma);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 1200, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 8) <= 1);
        for (const auto& c : path) LCHECK(!(c[0] >= 3 && c[0] <= 4 && std::abs(c[2]) <= 4));
    }
    // An open fence gate, both halves: a mob walks through it.
    {
        Level level = wallWithDoorway(reg.with(*gate, "open", "true"), reg.with(*gate, "open", "true"));
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false);
        LCHECK(pathTouches(path, 3, 0, 0));
        LCHECK(!path.empty() && std::abs(path.back()[0] - 6) <= 1);
    }
    // A villager opens a closed wooden door, but never an iron one.
    {
        MobPathOptions opening;
        opening.canOpenDoors = true;
        Level level = wallWithDoorway(*door, reg.with(*door, "half", "upper"));
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false, 4, opening);
        LCHECK(pathTouches(path, 3, 0, 0));
        LCHECK(!path.empty() && std::abs(path.back()[0] - 6) <= 1);
        Level iron = wallWithDoorway(*ironDoor, reg.with(*ironDoor, "half", "upper"));
        const auto blocked = findMobPath(iron, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false, 4, opening);
        for (const auto& c : blocked) LCHECK(!(c[0] == 3 && c[2] == 0));
    }
    // The footprint is floor(width + 1) cells across and floor(height + 1) high: a 0.9-wide mob fits a one-block gap, a 1.2-wide one needs two cells across;
    // a 1.8-tall mob needs two cells of headroom, a 0.9-tall one fits under a one-block ceiling.
    {
        Level gap = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 2; ++y) gap.setBlock(3, y, z, z == 0 ? Block::Air : *stone);
        }
        const auto slim = findMobPath(gap, {0, 0, 0}, {6, 0, 0}, 0.9f, 1.8f, 600, false);
        LCHECK(pathTouches(slim, 3, 0, 0));
        const auto wide = findMobPath(gap, {0, 0, 0}, {6, 0, 0}, 1.2f, 1.8f, 600, false);
        for (const auto& c : wide) LCHECK(!(c[0] == 3 && c[2] == 0));
        // Two cells wide at z = 0 and 1: the 1.2-wide mob fits when its footprint stands on z = 0.
        Level wideGap = gap;
        for (int y = 0; y <= 2; ++y) wideGap.setBlock(3, y, 1, Block::Air);
        const auto fits = findMobPath(wideGap, {0, 0, 0}, {6, 0, 0}, 1.2f, 1.8f, 800, false);
        LCHECK(std::any_of(fits.begin(), fits.end(), [](const std::array<int, 3>& c) { return c[0] >= 3; }));
    }
    {
        // A one-block-high tunnel through x = 3..5: the roof is stone at y = 1, the walls stone except at z = 0, y = 0.
        Level tunnel = flatWorld(*stone);
        for (int x = 3; x <= 5; ++x) {
            for (int z = -4; z <= 4; ++z) {
                tunnel.setBlock(x, 1, z, *stone);
                tunnel.setBlock(x, 0, z, z == 0 ? Block::Air : *stone);
            }
        }
        const auto tall = findMobPath(tunnel, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 600, false);
        for (const auto& c : tall) LCHECK(!(c[0] == 3 && c[2] == 0));
        const auto shortMob = findMobPath(tunnel, {0, 0, 0}, {6, 0, 0}, 0.6f, 0.9f, 600, false);
        LCHECK(pathTouches(shortMob, 3, 0, 0));
        LCHECK(!shortMob.empty() && std::abs(shortMob.back()[0] - 6) <= 1);
    }
    // A five-block drop is one too many (four is the most).
    {
        Level level = flatWorld(*stone);
        for (int x = 3; x <= 12; ++x) {
            for (int z = -6; z <= 6; ++z) {
                for (int y = -5; y <= -1; ++y) level.setBlock(x, y, z, Block::Air);
            }
        }
        const auto path = findMobPath(level, {0, 0, 0}, {8, -5, 0}, 0.6f, 1.8f, 900, false, 4);
        for (const auto& c : path) LCHECK(c[1] >= -4);
    }
}

// Rules checked against the real 26.4.1 bytecode/source: PathNavigation.maxVisitedNodes, GroundPathNavigation.findSurfacePosition's inclusive
// build-height scan and legacy isSolid(), the pathfindable overrides (farmland, cauldrons, bamboo), and WalkNodeEvaluator.getStart's airborne scan.
void testMobPath26() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const BlockRegistry& reg = blockRegistry();
    const auto stone = reg.find("stone");
    const auto farmland = reg.find("farmland");
    const auto bamboo = reg.find("bamboo");
    const auto cauldron = reg.find("cauldron");
    LCHECK(stone.has_value() && farmland.has_value() && bamboo.has_value() && cauldron.has_value());
    if (!stone || !farmland || !bamboo || !cauldron) return;

    // PathNavigation.maxVisitedNodes = floor(getMaxPathLength() * 16), getMaxPathLength = max(FOLLOW_RANGE, 16): no 160..1024 clamp.
    {
        const MobSpecies* dragon = mobSpecies("ender_dragon");
        const MobSpecies* pig = mobSpecies("pig");
        const MobSpecies* zombie = mobSpecies("zombie");
        LCHECK(dragon != nullptr && pig != nullptr && zombie != nullptr);
        if (dragon) LCHECK(mobPathBudget(*dragon) == 2400);  // 150 * 16
        if (pig) LCHECK(mobPathBudget(*pig) == 256);         // 16 * 16
        if (zombie) LCHECK(mobPathBudget(*zombie) == 560);   // 35 * 16
        // PathNavigation.setRequiredPathLength raises maxPathLength = max(FOLLOW_RANGE, requiredPathLength):
        // Villager/CopperGolem/Allay/Bee 48, Fox 32; every other species stays at 16.
        if (const MobSpecies* villager = mobSpecies("villager")) LCHECK(mobPathBudget(*villager) == 768);
        if (const MobSpecies* copperGolem = mobSpecies("copper_golem")) LCHECK(mobPathBudget(*copperGolem) == 768);
        if (const MobSpecies* fox = mobSpecies("fox")) LCHECK(mobPathBudget(*fox) == 512);
        if (const MobSpecies* allay = mobSpecies("allay")) LCHECK(mobPathBudget(*allay) == 768);
        if (const MobSpecies* bee = mobSpecies("bee")) LCHECK(mobPathBudget(*bee) == 768);
        if (const MobSpecies* trader = mobSpecies("wandering_trader")) LCHECK(mobPathBudget(*trader) == 256);
    }

    // PathNavigation.getMaxPathLength = max(FOLLOW_RANGE, requiredPathLength) is also the maxPathLength handed to PathFinder,
    // so a villager (48) reaches a goal twenty blocks out; its follow range alone (16) would stop the search short.
    {
        const MobSpecies* villager = mobSpecies("villager");
        const MobSpecies* fox = mobSpecies("fox");
        const MobSpecies* bee = mobSpecies("bee");
        const MobSpecies* allay = mobSpecies("allay");
        const MobSpecies* copperGolem = mobSpecies("copper_golem");
        const MobSpecies* llama = mobSpecies("llama");
        const MobSpecies* pig = mobSpecies("pig");
        const MobSpecies* zombie = mobSpecies("zombie");
        LCHECK(villager && fox && bee && allay && copperGolem && llama && pig && zombie);
        if (villager && fox && bee && allay && copperGolem && llama && pig && zombie) {
            LCHECK(mobSpeciesPathOptions(*villager).maxDistance == 48.0f);
            LCHECK(mobSpeciesPathOptions(*fox).maxDistance == 32.0f);
            LCHECK(mobSpeciesPathOptions(*bee).maxDistance == 48.0f);
            LCHECK(mobSpeciesPathOptions(*allay).maxDistance == 48.0f);
            LCHECK(mobSpeciesPathOptions(*copperGolem).maxDistance == 48.0f);
            LCHECK(mobSpeciesPathOptions(*llama).maxDistance == 40.0f);
            LCHECK(mobSpeciesPathOptions(*pig).maxDistance == 16.0f);
            LCHECK(mobSpeciesPathOptions(*zombie).maxDistance == 35.0f);
            Level level = flatWorld(*stone);
            const MobPathResult path = findMobPathFrom(level, 0.5, 0.0, 0.5, true, false, 0.6f, 1.8f, {20, 0, 0}, mobPathBudget(*villager),
                                                       mobSpeciesPathOptions(*villager));
            LCHECK(!path.cells.empty());
            LCHECK(!path.cells.empty() && path.cells.back()[0] >= 19);
        }
    }

    // GroundPathNavigation.findSurfacePosition: scans with inclusive world bounds and legacy isSolid().
    const auto cellAt = [](const std::array<int, 3>& c, int x, int y, int z) { return c[0] == x && c[1] == y && c[2] == z; };
    const auto goalAt = [&](const std::optional<std::array<int, 3>>& p, int x, int y, int z) { return p.has_value() && cellAt(*p, x, y, z); };
    {
        Level level = flatWorld(*stone);
        const auto surface = mobPathAdjustGoal(level, {0, 40, 0});
        LCHECK(goalAt(surface, 0, 0, 0));
        const auto top = mobPathAdjustGoal(level, {0, kMaxY - 1, 0});
        LCHECK(goalAt(top, 0, 0, 0));
        // Below the minimum: the down scan falls out of the world, the up scan starts at pos.y + 1 and stops on the first non-air cell.
        const auto belowFloor = mobPathAdjustGoal(level, {0, kMinY - 1, 0});
        LCHECK(goalAt(belowFloor, 0, 0, 0));
        // Above the maximum: outside-build-height is air, so the down scan still finds the stone floor at y = -1 and returns y = 0.
        const auto aboveCeiling = mobPathAdjustGoal(level, {0, kMaxY + 5, 0});
        LCHECK(goalAt(aboveCeiling, 0, 0, 0));
        // An unloaded chunk still has no target.
        LCHECK(!mobPathAdjustGoal(level, {1000, 0, 0}).has_value());
    }
    {
        Level level = flatWorld(*stone);
        level.setBlock(0, 0, 0, *farmland);
        level.setBlock(0, 1, 0, *farmland);
        const auto solid = mobPathAdjustGoal(level, {0, 0, 0});
        LCHECK(goalAt(solid, 0, 2, 0));  // farmland is legacy-solid even though its collision shape is not a cube
        level.setBlock(0, 2, 0, *farmland);
        const auto fromSolid = mobPathAdjustGoal(level, {0, 1, 0});
        LCHECK(goalAt(fromSolid, 0, 3, 0));  // solid habitat pushes up through farmland
    }

    // Legacy isSolid() (BlockBehaviour.calculateSolid): farmland is solid through its bounds size, bamboo through forceSolidOn(),
    // cauldron through its full-height shell bounds, and a ladder is forceSolidOff().
    const auto ladder = reg.find("ladder");
    LCHECK(ladder.has_value());
    LCHECK(mobBlocks(*farmland));
    LCHECK(mobBlocks(*bamboo));
    LCHECK(mobBlocks(*cauldron));
    if (ladder) LCHECK(!mobBlocks(*ladder));

    // Farmland, cauldron and bamboo are all pathfindable=false in 26.4.1: a doorway made of them is not walkable and must be walked around.
    const auto wallWith = [&](Block blocker) {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 1; ++y) level.setBlock(3, y, z, z == 0 ? blocker : *stone);
        }
        return level;
    };
    const Block blockers[3] = {*farmland, *cauldron, *bamboo};
    for (Block blocker : blockers) {
        Level level = wallWith(blocker);
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 1600, false);
        const bool throughDoorway = std::any_of(path.begin(), path.end(), [](const std::array<int, 3>& c) { return c[0] == 3 && c[2] == 0; });
        LCHECK(!throughDoorway);
        LCHECK(!path.empty());
        if (!path.empty()) {
            LCHECK(std::abs(path.back()[0] - 6) <= 1);
            LCHECK(std::abs(path.back()[2]) <= 1);
        }
    }

    // The remaining 26.4.1 BlockBehaviour.isPathfindable=false families (CrossCollisionBlock bars/panes, ChainBlock, RodBlock,
    // LanternBlock, ChestBlock and CopperGolemStatueBlock/ShelfBlock): none may be walked through on land.
    {
        static constexpr const char* blockers[] = {
            "iron_bars", "glass_pane", "copper_bars", "waxed_oxidized_copper_bars", "iron_chain", "copper_chain", "waxed_oxidized_copper_chain",
            "end_rod", "lightning_rod", "waxed_oxidized_lightning_rod", "copper_lantern", "waxed_oxidized_copper_lantern", "copper_chest",
            "waxed_oxidized_copper_chest", "copper_golem_statue", "exposed_copper_golem_statue", "waxed_oxidized_copper_golem_statue", "oak_shelf",
        };
        for (const char* blockerName : blockers) {
            const auto blocker = reg.find(blockerName);
            LCHECK(blocker.has_value());
            if (!blocker) continue;
            Level level = wallWith(*blocker);
            const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 1600, false);
            const bool throughDoorway = std::any_of(path.begin(), path.end(), [](const std::array<int, 3>& c) { return c[0] == 3 && c[2] == 0; });
            LCHECK(!throughDoorway);
        }
    }

    // SnowLayerBlock.isPathfindable(LAND) is layers < 5; 5 or more layers block on land (WATER and AIR are false for every layer).
    {
        const auto snow = reg.find("snow");
        LCHECK(snow.has_value());
        if (snow) {
            Level level = flatWorld(*stone);
            level.setBlock(3, 0, 0, *snow);
            LCHECK(pathTouches(findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 1600, false), 3, 0, 0));
            Block deepSnow = *snow;
            for (int layer = 2; layer <= 5; ++layer) deepSnow = reg.with(deepSnow, "layers", std::to_string(layer));
            level.setBlock(3, 0, 0, deepSnow);
            const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 1600, false);
            LCHECK(!pathTouches(path, 3, 0, 0));
        }
    }

    // GroundPathNavigation/InteractWithDoor: copper doors are in mob_interactable_doors and open by hand, so a villager opens
    // both halves of a closed copper door at its next path node (and its sound is block.copper_door.open).
    {
        const auto copperDoor = reg.find("copper_door");
        LCHECK(copperDoor.has_value());
        if (copperDoor) {
            Level level = flatWorld(*stone);
            level.setBlock(3, 0, 0, *copperDoor);
            level.setBlock(3, 1, 0, reg.with(*copperDoor, "half", "upper"));
            MobsHost host;
            host.setBlock = [&level](int x, int y, int z, Block b) {
                level.setBlock(x, y, z, b);
                return true;
            };
            std::vector<std::string> sounds;
            host.sound = [&sounds](const std::string& event, double, double, double, float, float, bool) { sounds.push_back(event); };
            Mobs mobs(host, 7);
            Mob* villager = mobs.spawn("villager", 1.5, 0.0, 0.5, true);
            LCHECK(villager != nullptr);
            if (villager) {
                villager->onGround = true;
                villager->path = {{2, 0, 0}, {3, 0, 0}, {4, 0, 0}};
                villager->pathKinds = {MobPathKind::Walkable, MobPathKind::WalkableDoor, MobPathKind::Walkable};
                villager->pathIndex = 1;
                villager->pathGoal = {4, 0, 0};
                MobTick in;
                in.level = &level;
                in.player = {60.5, 0.0, 0.5};
                in.playerEyeY = 1.62;
                in.playerTargetable = true;
                in.difficulty = 2;
                in.dayTime = 6000;
                in.daylightBurns = false;
                in.spawnMobs = false;
                in.spawnMonsters = false;
                mobs.tick(in);
                LCHECK(reg.get(level.block(3, 0, 0), "open") == "true");
                LCHECK(reg.get(level.block(3, 1, 0), "open") == "true");
                LCHECK(std::find(sounds.begin(), sounds.end(), "block.copper_door.open") != sounds.end());
            }
        }
    }

    // WalkNodeEvaluator.getStart's airborne scan uses isPathfindable(LAND), not collision shape: farmland stops the scan at y = 1.
    {
        Level level = flatWorld(*stone);
        level.setBlock(0, 0, 0, *farmland);
        const auto start = mobPathStart(level, 0.5, 2.0, 0.5, 0.6f, 1.8f, false, false);
        LCHECK(cellAt(start, 0, 1, 0));
        level.setBlock(0, 0, 0, *bamboo);
        const auto bambooStart = mobPathStart(level, 0.5, 2.0, 0.5, 0.6f, 1.8f, false, false);
        LCHECK(cellAt(bambooStart, 0, 1, 0));
    }

    // WalkNodeEvaluator.isDiagonalValid: a mob wider than 1.0 may not cut a diagonal past a neighbour with a positive costMalus.
    {
        Level level = flatWorld(*stone);
        const auto water = reg.find("water");
        LCHECK(water.has_value());
        if (water) {
            // A 3x3 room (x 0..2, z 0..2) walled in stone at y = 0..2. A 1.2-wide mob stands at (0,0,0) with wet cell (1,0,0) at its side.
            for (int x = -1; x <= 3; ++x) {
                for (int z = -1; z <= 3; ++z) {
                    if (x >= 0 && x <= 2 && z >= 0 && z <= 2) continue;
                    for (int y = 0; y <= 2; ++y) level.setBlock(x, y, z, *stone);
                }
            }
            level.setBlock(1, 0, 0, *water);
            const auto path = findMobPath(level, {0, 0, 0}, {1, 0, 1}, 1.2f, 1.8f, 300, false);
            LCHECK(!path.empty());
            // A direct diagonal would be one step to (1,0,1); the wide-mob rule forces at least two steps via a cardinal neighbour.
            if (!path.empty()) LCHECK(!cellAt(path.front(), 1, 0, 1));
        }
    }

    // Mob.getMaxFallDistance() with no target is floor(0 + 3) = 3: a four-block drop is one block too far.
    {
        Level level = flatWorld(*stone);
        for (int x = 3; x <= 12; ++x) {
            for (int z = -32; z <= 47; ++z) {
                for (int y = -4; y <= -1; ++y) level.setBlock(x, y, z, Block::Air);
            }
        }
        const auto path = findMobPath(level, {0, 0, 0}, {8, -4, 0}, 0.6f, 1.8f, 600, false);
        LCHECK(!path.empty());
        for (const auto& c : path) LCHECK(c[1] >= 0);
    }

    const auto water = reg.find("water");
    LCHECK(water.has_value());
    if (water) {
        // AmphibiousNodeEvaluator: prepare puts WATER at 0 and WALKABLE at 6, so an amphibious mob crosses water; shallow water
        // (a WATER cell beside its BLOCKED floor) is WATER_BORDER (4).
        Level shallow = flatWorld(*stone);
        for (int x = 3; x <= 5; ++x) {
            for (int z = -2; z <= 2; ++z) shallow.setBlock(x, 0, z, *water);
        }
        const auto dry = findMobPath(shallow, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 1200, false);
        LCHECK(!dry.empty());
        LCHECK(!pathTouches(dry, 4, 0, 0));  // default ground mob detours around the pool
        MobPathOptions amphib;
        amphib.amphibious = true;
        const auto wet = findMobPathDetailed(shallow, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 1200, false, 3, amphib);
        bool crossed = false, borderKind = false;
        for (std::size_t i = 0; i < wet.cells.size(); ++i) {
            if (wet.cells[i] == std::array<int, 3>{4, 0, 0}) {
                crossed = true;
                borderKind = i < wet.kinds.size() && wet.kinds[i] == MobPathKind::WaterBorder;
            }
        }
        LCHECK(crossed);
        LCHECK(borderKind);

        // AmphibiousNodeEvaluator.getNeighbors adds the vertical WATER neighbour below: a 3-deep pool's interior cell is WATER
        // (no BLOCKED neighbour) and an amphibious mob can step down into it; a merely floating mob cannot.
        Level deep = flatWorld(*stone);
        for (int x = 2; x <= 6; ++x) {
            for (int z = -2; z <= 2; ++z) {
                for (int y = -2; y <= 0; ++y) deep.setBlock(x, y, z, *water);
            }
        }
        MobPathOptions amphibExact = amphib;
        amphibExact.reachRange = 0;
        const auto deepPath = findMobPath(deep, {0, 0, 0}, {4, -1, 0}, 0.6f, 1.8f, 1200, false, 3, amphibExact);
        LCHECK(pathTouches(deepPath, 4, -1, 0));
        MobPathOptions floatOnly;
        floatOnly.canFloat = true;
        floatOnly.reachRange = 0;
        const auto floatPath = findMobPath(deep, {0, 0, 0}, {4, -1, 0}, 0.6f, 1.8f, 1200, false, 3, floatOnly);
        LCHECK(!pathTouches(floatPath, 4, -1, 0));
    }

    // Mob.canStandOnFluid (Strider): getStart climbs the fluid column the mob stands in and starts on its top block.
    {
        const auto lava = reg.find("lava");
        LCHECK(lava.has_value());
        if (lava) {
            Level level = flatWorld(*stone);
            for (int y = 0; y <= 2; ++y) level.setBlock(0, y, 0, *lava);
            MobPathOptions strider;
            strider.canStandOnFluid = true;
            const auto start = mobPathStart(level, 0.5, 0.0, 0.5, 0.9f, 1.7f, false, false, strider);
            LCHECK(cellAt(start, 0, 2, 0));
        }
    }

    // getPathTypeOfMob's large-mob cap uses entityWidth = floor(bbWidth + 1) > 1, so a width of exactly 1.0 counts as large:
    // a dry footprint cell whose neighbour sees water becomes BIG_MOBS_CLOSE_TO_DANGER (4) instead of WATER_BORDER (8).
    if (water) {
        Level level = flatWorld(*stone);
        level.setBlock(3, 0, 0, *water);
        MobPathOptions exact;
        exact.reachRange = 0;
        const auto kindAtCell = [](const MobPathResult& r, const std::array<int, 3>& at, MobPathKind* out) {
            for (std::size_t i = 0; i < r.cells.size(); ++i) {
                if (r.cells[i] == at) {
                    *out = i < r.kinds.size() ? r.kinds[i] : MobPathKind::Walkable;
                    return true;
                }
            }
            return false;
        };
        const auto wide = findMobPathDetailed(level, {0, 0, 0}, {1, 0, 0}, 1.0f, 1.8f, 300, false, 3, exact);
        MobPathKind wideKind = MobPathKind::Blocked;
        LCHECK(kindAtCell(wide, {1, 0, 0}, &wideKind));
        LCHECK(wideKind == MobPathKind::BigMobsCloseToDanger);
        const auto narrow = findMobPathDetailed(level, {0, 0, 0}, {1, 0, 0}, 0.99f, 1.8f, 300, false, 3, exact);
        MobPathKind narrowKind = MobPathKind::Blocked;
        LCHECK(kindAtCell(narrow, {1, 0, 0}, &narrowKind));
        LCHECK(narrowKind == MobPathKind::Walkable);
    }

    // 26.4.1 species path profiles: NodeEvaluator flags and per-PathType malus overrides, straight from the client constructors
    // and class hierarchy (Animal fire malus, AbstractVillager, AbstractPiglin, Zombie, Humanoid/Flying/Amphibious navigators).
    {
        const auto fire = [](const MobSpecies* s) {
            return s && s->path.malusOverride(MobPathKind::FireInNeighbor) == std::optional<float>(16.0f) &&
                   s->path.malusOverride(MobPathKind::Fire) == std::optional<float>(-1.0f);
        };
        const auto malusIs = [](const MobSpecies* s, MobPathKind k, float v) {
            return s && s->path.malusOverride(k) == std::optional<float>(v);
        };
        const auto noMalus = [](const MobSpecies* s, MobPathKind k) { return s && !s->path.malusOverride(k).has_value(); };
        const auto canFloat = [](const MobSpecies* s) { return s && s->path.canFloat; };
        const auto opensDoors = [](const MobSpecies* s) { return s && s->path.canOpenDoors; };

        // Animal subclasses (Animal's constructor sets FIRE_IN_NEIGHBOR 16 / FIRE -1) whose FloatGoal/setCanFloat sets canFloat.
        for (const char* id : {"pig", "cow", "sheep", "mooshroom", "wolf", "ocelot", "cat", "polar_bear", "panda", "rabbit",
                               "horse", "donkey", "mule", "skeleton_horse", "zombie_horse", "llama", "camel", "armadillo", "sniffer"}) {
            const MobSpecies* s = mobSpecies(id);
            LCHECK(s != nullptr);
            LCHECK(fire(s));
            LCHECK(canFloat(s));
        }
        for (const char* id : {"hoglin", "frog", "turtle", "axolotl"}) {
            const MobSpecies* s = mobSpecies(id);
            LCHECK(s != nullptr);
            LCHECK(fire(s));
            LCHECK(s && !s->path.canFloat);
        }
        // Animal fire override + its own malus overrides.
        const MobSpecies* chicken = mobSpecies("chicken");
        const MobSpecies* wolf = mobSpecies("wolf");
        const MobSpecies* goat = mobSpecies("goat");
        const MobSpecies* fox = mobSpecies("fox");
        const MobSpecies* strider = mobSpecies("strider");
        const MobSpecies* frog = mobSpecies("frog");
        const MobSpecies* sniffer = mobSpecies("sniffer");
        const MobSpecies* turtle = mobSpecies("turtle");
        const MobSpecies* axolotl = mobSpecies("axolotl");
        const MobSpecies* parrot = mobSpecies("parrot");
        const MobSpecies* bee = mobSpecies("bee");
        LCHECK(chicken && wolf && goat && fox && strider && frog && sniffer && turtle && axolotl && parrot && bee);
        LCHECK(malusIs(chicken, MobPathKind::Water, 0.0f));
        for (const MobSpecies* s : {wolf, goat}) {
            LCHECK(malusIs(s, MobPathKind::PowderSnow, -1.0f));
            LCHECK(malusIs(s, MobPathKind::OnTopOfPowderSnow, -1.0f));
        }
        LCHECK(goat && goat->path.canFloat);
        LCHECK(malusIs(fox, MobPathKind::DamagingInNeighbor, 0.0f));
        LCHECK(malusIs(fox, MobPathKind::Damaging, 0.0f));
        LCHECK(fox && fox->path.canFloat && fox->requiredPathLength == 32.0f);
        LCHECK(malusIs(strider, MobPathKind::Water, -1.0f));
        LCHECK(malusIs(strider, MobPathKind::Lava, 0.0f));
        LCHECK(malusIs(strider, MobPathKind::FireInNeighbor, 0.0f));
        LCHECK(malusIs(strider, MobPathKind::Fire, 0.0f));
        LCHECK(strider && strider->path.canStandOnFluid && !strider->path.canFloat);
        LCHECK(malusIs(frog, MobPathKind::Water, 4.0f));
        LCHECK(malusIs(frog, MobPathKind::DropDown, -1.0f));
        LCHECK(frog && frog->path.amphibious && frog->path.frog && frog->path.prefersShallowSwimming && !frog->path.canFloat);
        LCHECK(sniffer && sniffer->path.snifferWater && sniffer->path.canFloat);
        LCHECK(malusIs(sniffer, MobPathKind::Water, -1.0f));
        LCHECK(malusIs(sniffer, MobPathKind::OnTopOfPowderSnow, -1.0f));
        LCHECK(malusIs(sniffer, MobPathKind::DamageCautious, -1.0f));
        LCHECK(malusIs(turtle, MobPathKind::Water, 0.0f));
        LCHECK(malusIs(turtle, MobPathKind::DoorIronClosed, -1.0f));
        LCHECK(malusIs(turtle, MobPathKind::DoorWoodClosed, -1.0f));
        LCHECK(malusIs(turtle, MobPathKind::DoorOpen, -1.0f));
        LCHECK(turtle && turtle->path.amphibious);
        LCHECK(malusIs(axolotl, MobPathKind::Water, 0.0f));
        LCHECK(axolotl && axolotl->path.amphibious);
        LCHECK(malusIs(parrot, MobPathKind::FireInNeighbor, -1.0f));
        LCHECK(malusIs(parrot, MobPathKind::Fire, -1.0f));
        LCHECK(malusIs(parrot, MobPathKind::AvoidInAir, -1.0f));
        LCHECK(parrot && parrot->path.canFloat && !parrot->path.canOpenDoors);
        LCHECK(malusIs(bee, MobPathKind::FireInNeighbor, 16.0f));
        LCHECK(malusIs(bee, MobPathKind::Fire, -1.0f));
        LCHECK(malusIs(bee, MobPathKind::Water, -1.0f));
        LCHECK(malusIs(bee, MobPathKind::WaterBorder, 16.0f));
        LCHECK(malusIs(bee, MobPathKind::AvoidInAir, -1.0f));
        LCHECK(malusIs(bee, MobPathKind::Fence, -1.0f));
        LCHECK(bee && bee->path.canFloat && !bee->path.canOpenDoors && bee->requiredPathLength == 48.0f);  // FloatGoal runs after createNavigation

        // Villagers, traders, illagers, piglins, copper golem and undead.
        const MobSpecies* villager = mobSpecies("villager");
        const MobSpecies* trader = mobSpecies("wandering_trader");
        const MobSpecies* vindicator = mobSpecies("vindicator");
        const MobSpecies* piglin = mobSpecies("piglin");
        const MobSpecies* brute = mobSpecies("piglin_brute");
        const MobSpecies* copperGolem = mobSpecies("copper_golem");
        const MobSpecies* zombie = mobSpecies("zombie");
        const MobSpecies* husk = mobSpecies("husk");
        const MobSpecies* zombieVillager = mobSpecies("zombie_villager");
        const MobSpecies* drowned = mobSpecies("drowned");
        const MobSpecies* zoglin = mobSpecies("zoglin");
        LCHECK(villager && trader && vindicator && piglin && brute && copperGolem && zombie && husk && zombieVillager && drowned && zoglin);
        LCHECK(villager && villager->path.canOpenDoors && villager->path.canFloat && fire(villager) && villager->requiredPathLength == 48.0f);
        LCHECK(trader && trader->path.canFloat && !trader->path.canOpenDoors && fire(trader) && trader->requiredPathLength == 16.0f);
        LCHECK(opensDoors(vindicator) && canFloat(vindicator));
        for (const MobSpecies* s : {piglin, brute}) {
            LCHECK(opensDoors(s));
            LCHECK(fire(s));
            LCHECK(s && !s->path.canFloat);
        }
        LCHECK(copperGolem && copperGolem->path.canOpenDoors && !copperGolem->path.canFloat && copperGolem->requiredPathLength == 48.0f);
        LCHECK(malusIs(copperGolem, MobPathKind::FireInNeighbor, 16.0f));
        LCHECK(malusIs(copperGolem, MobPathKind::DamagingInNeighbor, 16.0f));
        LCHECK(malusIs(copperGolem, MobPathKind::Fire, -1.0f));
        for (const MobSpecies* s : {zombie, husk, zombieVillager}) {
            LCHECK(s && !s->path.canOpenDoors && !s->path.canFloat);
            LCHECK(noMalus(s, MobPathKind::Fire));
            LCHECK(noMalus(s, MobPathKind::FireInNeighbor));
        }
        LCHECK(drowned && drowned->path.amphibious && !drowned->path.canOpenDoors);
        LCHECK(malusIs(drowned, MobPathKind::Water, 0.0f));
        LCHECK(zoglin && !zoglin->path.canFloat && noMalus(zoglin, MobPathKind::Fire));
        const MobSpecies* witherSkeleton = mobSpecies("wither_skeleton");
        const MobSpecies* zombifiedPiglin = mobSpecies("zombified_piglin");
        LCHECK(malusIs(witherSkeleton, MobPathKind::Lava, 8.0f));
        LCHECK(malusIs(zombifiedPiglin, MobPathKind::Lava, 8.0f));
        LCHECK(noMalus(witherSkeleton, MobPathKind::Fire));
        LCHECK(noMalus(zombifiedPiglin, MobPathKind::Fire));

        // FloatGoal-only ground monsters/creatures, flying navigators, and the specialist overrides.
        for (const char* id : {"creeper", "spider", "cave_spider", "silverfish", "endermite", "slime", "magma_cube", "vex",
                               "pillager", "evoker", "illusioner", "witch"}) {
            const MobSpecies* s = mobSpecies(id);
            LCHECK(s != nullptr);
            LCHECK(canFloat(s));
            LCHECK(s && !s->path.canOpenDoors && noMalus(s, MobPathKind::Fire));
        }
        const MobSpecies* enderman = mobSpecies("enderman");
        const MobSpecies* blaze = mobSpecies("blaze");
        const MobSpecies* ravager = mobSpecies("ravager");
        const MobSpecies* breeze = mobSpecies("breeze");
        const MobSpecies* creaking = mobSpecies("creaking");
        const MobSpecies* warden = mobSpecies("warden");
        const MobSpecies* allay = mobSpecies("allay");
        const MobSpecies* wither = mobSpecies("wither");
        const MobSpecies* camel = mobSpecies("camel");
        const MobSpecies* llama = mobSpecies("llama");
        LCHECK(enderman && blaze && ravager && breeze && creaking && warden && allay && wither && camel && llama);
        LCHECK(malusIs(enderman, MobPathKind::Water, -1.0f));
        LCHECK(canFloat(enderman) && noMalus(enderman, MobPathKind::Fire));
        LCHECK(malusIs(blaze, MobPathKind::Water, -1.0f));
        LCHECK(malusIs(blaze, MobPathKind::Lava, 8.0f));
        LCHECK(malusIs(blaze, MobPathKind::FireInNeighbor, 0.0f));
        LCHECK(malusIs(blaze, MobPathKind::Fire, 0.0f));
        LCHECK(blaze && !blaze->path.canFloat);
        LCHECK(malusIs(ravager, MobPathKind::Leaves, 0.0f));
        LCHECK(canFloat(ravager) && noMalus(ravager, MobPathKind::Fire));
        LCHECK(malusIs(breeze, MobPathKind::OnTopOfDropDown, -1.0f));
        LCHECK(malusIs(breeze, MobPathKind::Fire, -1.0f));
        LCHECK(breeze && !breeze->path.canFloat && noMalus(breeze, MobPathKind::FireInNeighbor));
        LCHECK(creaking && creaking->path.canFloat);
        LCHECK(malusIs(creaking, MobPathKind::Damaging, 8.0f) && malusIs(creaking, MobPathKind::PowderSnow, 8.0f) && malusIs(creaking, MobPathKind::Lava, 8.0f));
        LCHECK(malusIs(creaking, MobPathKind::Fire, 0.0f) && malusIs(creaking, MobPathKind::FireInNeighbor, 0.0f));
        LCHECK(warden && warden->path.canFloat);
        LCHECK(malusIs(warden, MobPathKind::UnpassableRail, 0.0f) && malusIs(warden, MobPathKind::Damaging, 8.0f) && malusIs(warden, MobPathKind::PowderSnow, 8.0f));
        LCHECK(malusIs(warden, MobPathKind::Lava, 8.0f) && malusIs(warden, MobPathKind::Fire, 0.0f) && malusIs(warden, MobPathKind::FireInNeighbor, 0.0f));
        LCHECK(allay && allay->path.canFloat && !allay->path.canOpenDoors && allay->requiredPathLength == 48.0f);
        LCHECK(noMalus(allay, MobPathKind::Fire));
        LCHECK(wither && wither->path.canFloat && !wither->path.canOpenDoors && noMalus(wither, MobPathKind::Fire));
        LCHECK(camel && camel->path.canFloat && camel->path.canWalkOverFences && fire(camel));
        LCHECK(llama && llama->path.canFloat && llama->requiredPathLength == 40.0f && fire(llama));
        const MobSpecies* guardian = mobSpecies("guardian");
        LCHECK(malusIs(guardian, MobPathKind::Water, 0.0f) && noMalus(guardian, MobPathKind::Fire));
        for (const char* id : {"cod", "salmon", "pufferfish", "tropical_fish", "tadpole", "squid", "glow_squid", "dolphin"}) {
            const MobSpecies* s = mobSpecies(id);
            LCHECK(s != nullptr);
            LCHECK(malusIs(s, MobPathKind::Water, 0.0f));
            LCHECK(noMalus(s, MobPathKind::Fire));
        }
        for (const char* id : {"bat", "phantom", "ghast", "ender_dragon"}) {
            const MobSpecies* s = mobSpecies(id);
            LCHECK(s != nullptr);
            LCHECK(s && !s->path.canFloat && noMalus(s, MobPathKind::Fire));
        }

        // MobPathOptions carries the profile: flags, malus map, and the Sniffer's onPathfindingStart/Done WATER toggle.
        if (const MobSpecies* pig = mobSpecies("pig")) {
            const MobPathOptions o = mobSpeciesPathOptions(*pig);
            LCHECK(o.canFloat && !o.canOpenDoors && o.canPassDoors && !o.amphibious);
            LCHECK(o.malusOverride(MobPathKind::Fire) == std::optional<float>(-1.0f));
            LCHECK(o.malusOverride(MobPathKind::FireInNeighbor) == std::optional<float>(16.0f));
            LCHECK(!o.malusOverride(MobPathKind::Water).has_value());
        }
        if (sniffer) {
            const MobPathOptions dry = mobSpeciesPathOptions(*sniffer, false);
            const MobPathOptions wet = mobSpeciesPathOptions(*sniffer, true);
            LCHECK(dry.canFloat && dry.malusOverride(MobPathKind::Water) == std::optional<float>(-1.0f));
            LCHECK(wet.malusOverride(MobPathKind::Water) == std::optional<float>(0.0f));
            LCHECK(wet.malusOverride(MobPathKind::OnTopOfPowderSnow) == std::optional<float>(-1.0f));
            LCHECK(wet.malusOverride(MobPathKind::DamageCautious) == std::optional<float>(-1.0f));
            LCHECK(wet.malusOverride(MobPathKind::Fire) == std::optional<float>(-1.0f));
        }
        if (frog) {
            const MobPathOptions o = mobSpeciesPathOptions(*frog);
            LCHECK(o.amphibious && o.frog && o.prefersShallowSwimming && !o.canFloat);
            LCHECK(o.malusOverride(MobPathKind::Water) == std::optional<float>(4.0f));
            LCHECK(o.malusOverride(MobPathKind::DropDown) == std::optional<float>(-1.0f));
        }
        if (strider) {
            const MobPathOptions o = mobSpeciesPathOptions(*strider);
            LCHECK(o.canStandOnFluid && !o.canFloat);
            LCHECK(o.malusOverride(MobPathKind::Lava) == std::optional<float>(0.0f));
        }
    }

    // Generic malus overrides and species profiles reach the search in Java's order: default malus, legacy AbstractVillager fire,
    // Mob.setPathfindingMalus overrides, then AmphibiousNodeEvaluator.prepare's WATER 0 / WALKABLE 6 / WATER_BORDER 4 last.
    {
        const auto bush = reg.find("sweet_berry_bush");
        LCHECK(bush.has_value());
        if (bush) {
            Level level = flatWorld(*stone);
            level.setBlock(3, 0, 0, *bush);
            const MobSpecies* fox = mobSpecies("fox");
            const MobSpecies* pig = mobSpecies("pig");
            LCHECK(fox != nullptr && pig != nullptr);
            if (fox && pig) {
                const auto foxPath = findMobPathDetailed(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 1200, false, 3, mobSpeciesPathOptions(*fox));
                bool foxCrosses = false;
                for (std::size_t i = 0; i < foxPath.cells.size(); ++i) {
                    if (foxPath.cells[i] == std::array<int, 3>{3, 0, 0}) foxCrosses = i < foxPath.kinds.size() && foxPath.kinds[i] == MobPathKind::Damaging;
                }
                LCHECK(foxCrosses);
                const auto pigPath = findMobPathDetailed(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 1200, false, 3, mobSpeciesPathOptions(*pig));
                LCHECK(!pigPath.cells.empty());
                LCHECK(!pathTouches(pigPath.cells, 3, 0, 0));
            }
        }
        if (water) {
            Level shallow = flatWorld(*stone);
            for (int x = 3; x <= 5; ++x) {
                for (int z = -2; z <= 2; ++z) shallow.setBlock(x, 0, z, *water);
            }
            MobPathOptions groundOverride;
            groundOverride.reachRange = 0;
            groundOverride.setMalus(MobPathKind::Water, 0.0f);
            LCHECK(groundOverride.malusOverride(MobPathKind::Water) == std::optional<float>(0.0f));
            // The cells beside a pool are WATER_BORDER (malus 8) and keep their own cost: overriding only WATER 0 still routes round the pool.
            LCHECK(!pathTouches(findMobPath(shallow, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 1200, false, 3, groundOverride), 4, 0, 0));
            groundOverride.setMalus(MobPathKind::WaterBorder, 0.0f);
            LCHECK(pathTouches(findMobPath(shallow, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 1200, false, 3, groundOverride), 4, 0, 0));
            MobPathOptions amphibiousLast;
            amphibiousLast.reachRange = 0;
            amphibiousLast.amphibious = true;
            amphibiousLast.setMalus(MobPathKind::Water, -1.0f);
            LCHECK(pathTouches(findMobPath(shallow, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 1200, false, 3, amphibiousLast), 4, 0, 0));
            if (const MobSpecies* sniffer = mobSpecies("sniffer")) {
                MobPathOptions dry = mobSpeciesPathOptions(*sniffer, false);
                dry.reachRange = 0;
                const auto dryPath = findMobPath(shallow, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 1200, false, 3, dry);
                LCHECK(!dryPath.empty());
                LCHECK(!pathTouches(dryPath, 4, 0, 0));
                MobPathOptions wet = mobSpeciesPathOptions(*sniffer, true);
                wet.reachRange = 0;
                const auto wetPath = findMobPath(shallow, {0, 0, 0}, {8, 0, 0}, 0.6f, 1.8f, 1200, false, 3, wet);
                LCHECK(pathTouches(wetPath, 4, 0, 0));
            }
        }
    }

    // Door interaction is gated by the species' NodeEvaluator.canOpenDoors (not villager-only): a piglin and a copper golem
    // open a closed copper door at their next path node; a zombie walks up to it without opening it.
    {
        const auto copperDoor = reg.find("copper_door");
        LCHECK(copperDoor.has_value());
        if (copperDoor) {
            for (const char* opener : {"piglin", "copper_golem"}) {
                Level level = flatWorld(*stone);
                level.setBlock(3, 0, 0, *copperDoor);
                level.setBlock(3, 1, 0, reg.with(*copperDoor, "half", "upper"));
                MobsHost host;
                host.setBlock = [&level](int x, int y, int z, Block b) {
                    level.setBlock(x, y, z, b);
                    return true;
                };
                std::vector<std::string> sounds;
                host.sound = [&sounds](const std::string& event, double, double, double, float, float, bool) { sounds.push_back(event); };
                Mobs mobs(host, 7);
                Mob* mob = mobs.spawn(opener, 1.5, 0.0, 0.5, true);
                LCHECK(mob != nullptr);
                if (mob) {
                    mob->onGround = true;
                    mob->path = {{2, 0, 0}, {3, 0, 0}, {4, 0, 0}};
                    mob->pathKinds = {MobPathKind::Walkable, MobPathKind::WalkableDoor, MobPathKind::Walkable};
                    mob->pathIndex = 1;
                    mob->pathGoal = {4, 0, 0};
                    MobTick in;
                    in.level = &level;
                    in.player = {60.5, 0.0, 0.5};
                    in.playerEyeY = 1.62;
                    in.playerTargetable = true;
                    in.difficulty = 2;
                    in.dayTime = 6000;
                    in.daylightBurns = false;
                    in.spawnMobs = false;
                    in.spawnMonsters = false;
                    mobs.tick(in);
                    LCHECK(reg.get(level.block(3, 0, 0), "open") == "true");
                    LCHECK(reg.get(level.block(3, 1, 0), "open") == "true");
                    LCHECK(std::find(sounds.begin(), sounds.end(), "block.copper_door.open") != sounds.end());
                }
            }
            Level level = flatWorld(*stone);
            level.setBlock(3, 0, 0, *copperDoor);
            level.setBlock(3, 1, 0, reg.with(*copperDoor, "half", "upper"));
            MobsHost host;
            host.setBlock = [&level](int x, int y, int z, Block b) {
                level.setBlock(x, y, z, b);
                return true;
            };
            Mobs mobs(host, 7);
            Mob* zombie = mobs.spawn("zombie", 1.5, 0.0, 0.5, true);
            LCHECK(zombie != nullptr);
            if (zombie) {
                zombie->onGround = true;
                zombie->path = {{2, 0, 0}, {3, 0, 0}, {4, 0, 0}};
                zombie->pathKinds = {MobPathKind::Walkable, MobPathKind::WalkableDoor, MobPathKind::Walkable};
                zombie->pathIndex = 1;
                zombie->pathGoal = {4, 0, 0};
                MobTick in;
                in.level = &level;
                in.player = {60.5, 0.0, 0.5};
                in.playerEyeY = 1.62;
                in.playerTargetable = true;
                in.difficulty = 2;
                in.dayTime = 6000;
                in.daylightBurns = false;
                in.spawnMobs = false;
                in.spawnMonsters = false;
                mobs.tick(in);
                LCHECK(reg.get(level.block(3, 0, 0), "open") != "true");
            }
        }
    }
}

// PathNavigation.tick / doStuckDetection / resetTimeout / advancePath's stuck check, checked through a real brain tick.
void testMobNavigationParity() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    const auto makeTick = [](const Level& level) {
        MobTick in;
        in.level = &level;
        in.player = {60.5, 0.0, 0.5};
        in.playerEyeY = 1.62;
        in.playerTargetable = false;
        in.difficulty = 2;
        in.dayTime = 6000;
        in.daylightBurns = false;
        in.spawnMobs = false;
        in.spawnMonsters = false;
        return in;
    };

    // doStuckDetection's timeout path: resetTimeout leaves lastTimeoutCheck alone, and lastTimeoutCheck is stamped with
    // gameTime after timeoutPath() fires on the same tick.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 3.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->path = {{0, 0, 0}};
            pig->pathKinds = {MobPathKind::Walkable};
            pig->pathIndex = 0;
            pig->pathGoal = {0, 0, 0};
            pig->timeoutCachedNode = {0, 0, 0};
            pig->timeoutLimit = 1.0;
            pig->timeoutTimer = 4;
            pig->lastTimeoutCheck = 5;
            pig->navTick = 1;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(pig->path.empty());
            LCHECK(pig->lastTimeoutCheck == 100);
            LCHECK(pig->timeoutTimer == 0);
            LCHECK(pig->timeoutLimit == 0.0);
        }
    }

    // moveTo(Path, speed) only resets the stuck check when the path nodes changed: navigating to the same
    // still-active target again keeps lastStuckCheck and its saved position.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 13);
        (void)mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        (void)mobs.spawn("pig", 6.5, 0.0, 0.5, true);
        LCHECK(mobs.mobs().size() == 2);
        if (mobs.mobs().size() == 2) {
            Mob* pig = &mobs.mobs()[0];
            Mob* partner = &mobs.mobs()[1];
            pig->onGround = partner->onGround = true;
            pig->love = 600;
            partner->love = 600;
            pig->breedPartner = partner->id;
            pig->breedLoveTime = 0;
            pig->path = {{6, 0, 0}};
            pig->pathKinds = {MobPathKind::Walkable};
            pig->pathIndex = 0;
            pig->pathGoal = {6, 0, 0};
            pig->hasTargetPos = true;
            pig->navTick = 10;
            pig->lastStuckCheck = 5;
            pig->lastStuckCheckX = 11.0;
            pig->lastStuckCheckY = 12.0;
            pig->lastStuckCheckZ = 13.0;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(!pig->path.empty());
            LCHECK(pig->pathIndex == 0);
            LCHECK(pig->lastStuckCheck == 5);
            LCHECK(pig->lastStuckCheckX == 11.0 && pig->lastStuckCheckY == 12.0 && pig->lastStuckCheckZ == 13.0);
        }
    }

    // advancePath() calls resetStuckCheck() on every node advance: a pig that keeps advancing its path but cannot move
    // must not trip doStuckDetection's 100-tick movement check.
    {
        Level level = flatWorld(*stone);
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                if (dx == 0 && dz == 0) continue;
                for (int y = 0; y <= 1; ++y) level.setBlock(dx, y, dz, *stone);
            }
        }
        level.setBlock(0, 1, 0, *stone);
        MobsHost host;
        Mobs mobs(host, 11);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->path.assign(250, {0, 0, 0});
            pig->pathKinds.clear();
            pig->pathIndex = 0;
            pig->pathGoal = {0, 0, 0};
            MobTick in = makeTick(level);
            in.gameTime = 1000;
            for (int i = 0; i < 105; ++i) {
                ++in.gameTime;
                mobs.tick(in);
            }
            LCHECK(!pig->path.empty());
            LCHECK(pig->pathIndex >= 50);
        }
    }

    // AmphibiousPathNavigation: getTempMobPos is (x, y + height * 0.5, z) and canUpdatePath() is always true, so an
    // airborne frog on its node advances and records its stuck check at the body centre, where an off-ground pig
    // takes the base off-ground branch and stays on the node.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 17);
        Mob* spawnedFrog = mobs.spawn("frog", 0.5, 1.0, 0.5, true);
        LCHECK(spawnedFrog != nullptr);
        if (!spawnedFrog) return;
        const int frogId = spawnedFrog->id;
        Mob* spawnedPig = mobs.spawn("pig", 2.5, 1.0, 0.5, true);
        LCHECK(spawnedPig != nullptr);
        if (!spawnedPig) return;
        const int pigId = spawnedPig->id;
        Mob* frog = mobs.find(frogId);
        Mob* pig = mobs.find(pigId);
        LCHECK(frog != nullptr && pig != nullptr);
        if (frog && pig) {
            frog->onGround = pig->onGround = false;
            frog->path = {{0, 1, 0}};
            frog->pathKinds = {MobPathKind::Walkable};
            frog->pathIndex = 0;
            frog->pathGoal = {0, 1, 0};
            pig->path = {{2, 1, 0}};
            pig->pathKinds = {MobPathKind::Walkable};
            pig->pathIndex = 0;
            pig->pathGoal = {2, 1, 0};
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(frog->pathIndex == 1);
            LCHECK(std::abs(frog->lastStuckCheckY - (1.0 + static_cast<double>(frog->height) * 0.5)) < 1.0e-9);
            LCHECK(pig->pathIndex == 0);
        }
    }

    // PathNavigation.tick steers at the stored speedModifier; a goal ticking on a live path does not overwrite it with its own speed.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 19);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->path = {{0, 0, 0}, {1, 0, 0}};
            pig->pathKinds = {MobPathKind::Walkable, MobPathKind::Walkable};
            pig->pathIndex = 0;
            pig->pathGoal = {1, 0, 0};
            pig->navSpeed = 0.5f;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(pig->pathIndex == 1);
            LCHECK(std::abs(pig->moveSpeed - 0.5f) < 1.0e-6f);
        }
    }

    // AmphibiousPathNavigation.canMoveDirectly: in a liquid, a clear collider-free segment to the next node lets it cut the corner
    // even when the next-vs-next2 direction dot rule would not; a wall on that segment or dry land leaves the dot rule in charge.
    {
        const auto water = blockRegistry().find("water");
        LCHECK(water.has_value());
        if (water) {
            const auto runTurtleCase = [&](const char* label, bool waterAtFeet, bool wallOnSegment) {
                Level level = flatWorld(*stone);
                for (int x = 0; x <= 3; ++x)
                    for (int z = 0; z <= 3; ++z)
                        if (waterAtFeet) level.setBlock(x, 0, z, *water);
                if (wallOnSegment) level.setBlock(1, 0, 0, *stone);
                MobsHost host;
                Mobs mobs(host, 23);
                Mob* turtle = mobs.spawn("turtle", 0.5, 0.0, 0.5, true);
                LCHECK(turtle != nullptr);
                if (!turtle) return;
                turtle->inWater = waterAtFeet;
                turtle->onGround = false;
                turtle->path = {{1, 0, 0}, {1, 0, 1}};
                turtle->pathKinds = {MobPathKind::Walkable, MobPathKind::Walkable};
                turtle->pathIndex = 0;
                turtle->pathGoal = {1, 0, 1};
                MobTick in = makeTick(level);
                in.gameTime = 100;
                mobs.tick(in);
                LCHECK(std::string_view(label) == "clear" ? turtle->pathIndex == 1 : turtle->pathIndex == 0);
            };
            runTurtleCase("clear", true, false);
            runTurtleCase("wall", true, true);
            runTurtleCase("dry", false, false);
        }
    }

    // PathNavigation.shouldTargetNextNodeInDirection normalizes through Vec3.normalize, whose zero guard is
    // length < 9.999999747378752E-6 (1.0E-5f): a mob-to-next-node offset of 5e-5 still yields a direction, so the
    // normalized dot product is -1 and the corner cut advances the path. An offset below the guard normalizes to
    // ZERO and dot(ZERO, anything) is 0, so it does not. A dry amphibious turtle (tempPos = body centre) with the
    // current node one block above the next node sits just above the next node without reaching the current one.
    {
        const auto runTinyOffset = [&](double offset, bool expectAdvance) {
            Level level = flatWorld(*stone);
            MobsHost host;
            Mobs mobs(host, 29);
            Mob* turtle = mobs.spawn("turtle", 0.5, 3.0, 0.5, true);
            LCHECK(turtle != nullptr);
            if (!turtle) return;
            turtle->y = 3.0 + offset - static_cast<double>(turtle->height) * 0.5;
            turtle->onGround = false;
            turtle->inWater = false;
            turtle->inLava = false;
            turtle->path = {{0, 4, 0}, {0, 3, 0}};
            turtle->pathKinds = {MobPathKind::Walkable, MobPathKind::Walkable};
            turtle->pathIndex = 0;
            turtle->pathGoal = {0, 3, 0};
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(expectAdvance ? turtle->pathIndex == 1 : turtle->pathIndex == 0);
        };
        runTinyOffset(5.0e-5, true);
        runTinyOffset(5.0e-6, false);
    }

    // ServerLevel.sendBlockUpdated -> PathNavigation.shouldRecomputePath + recomputePath: a block whose collision shape changed near an active
    // path re-plans the mob immediately when more than 20 game ticks have passed since the last recompute. A wall put on the old path is avoided.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 31);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->vy = -0.08;  // (a grounded mob carries its falling speed into move(), so the first tick keeps onGround true)
            pig->path = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 0}, {5, 0, 0}, {6, 0, 0}, {7, 0, 0}, {8, 0, 0}, {9, 0, 0}};
            pig->pathKinds.assign(pig->path.size(), MobPathKind::Walkable);
            pig->pathIndex = 3;
            pig->pathGoal = {9, 0, 0};
            pig->hasTargetPos = true;  // (the layout of a path installed by createPath, whose targetPos survives for recomputePath)
            pig->timeLastRecompute = 0;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(pig->onGround);
            LCHECK(pathTouches(pig->path, 4, 0, 0));
            level.setBlock(4, 0, 0, *stone);
            level.setBlock(4, 1, 0, *stone);
            mobs.blockUpdated(4, 0, 0, Block::Air, *stone);
            LCHECK(!pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 100);
            LCHECK(pig->pathGoal[0] == 9 && pig->pathGoal[1] == 0 && pig->pathGoal[2] == 0);
            LCHECK(!pig->path.empty());
            LCHECK(!pathTouches(pig->path, 4, 0, 0));
            LCHECK(pig->path.front()[0] == 0 && pig->path.front()[1] == 0 && pig->path.front()[2] == 0);
        }
    }

    // A far block change (outside the remaining-node radius around the middle of mob and path end) or a block that keeps the same collision
    // shape does not touch the navigator, and a finished path never triggers a recompute.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 37);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->path = {{0, 0, 0}, {1, 0, 0}};
            pig->pathKinds = {MobPathKind::Walkable, MobPathKind::Walkable};
            pig->pathIndex = 1;
            pig->pathGoal = {1, 0, 0};
            pig->timeLastRecompute = 0;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            level.setBlock(8, 0, 0, *stone);
            mobs.blockUpdated(8, 0, 0, Block::Air, *stone);
            LCHECK(!pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 0);
            mobs.blockUpdated(1, 0, 0, *stone, *stone);
            LCHECK(!pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 0);
            pig->pathIndex = pig->path.size();
            mobs.blockUpdated(1, 0, 0, Block::Air, *stone);
            LCHECK(!pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 0);
        }
    }

    // Within 20 ticks of the last recompute, the block update sets hasDelayedRecomputation; the next ticks retry recomputePath at the start of
    // PathNavigation.tick until the gap is over 20, then rebuild the path to the same target and clear the flag.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 41);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->vy = -0.08;
            pig->path = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 0}, {5, 0, 0}, {6, 0, 0}, {7, 0, 0}, {8, 0, 0}, {9, 0, 0}};
            pig->pathKinds.assign(pig->path.size(), MobPathKind::Walkable);
            pig->pathIndex = 3;
            pig->pathGoal = {9, 0, 0};
            pig->hasTargetPos = true;
            pig->timeLastRecompute = 90;
            level.setBlock(4, 0, 0, *stone);
            level.setBlock(4, 1, 0, *stone);
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(pathTouches(pig->path, 4, 0, 0));
            mobs.blockUpdated(4, 0, 0, Block::Air, *stone);
            LCHECK(pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 90);
            LCHECK(pathTouches(pig->path, 4, 0, 0));
            in.gameTime = 110;
            mobs.tick(in);
            LCHECK(pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 90);
            LCHECK(pathTouches(pig->path, 4, 0, 0));
            in.gameTime = 111;
            mobs.tick(in);
            LCHECK(!pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 111);
            LCHECK(!pig->path.empty());
            LCHECK(!pathTouches(pig->path, 4, 0, 0));
        }
    }

    // recomputePath only runs while canUpdatePath() is true; an airborne ground mob keeps the delayed flag for a later tick.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 43);
        Mob* pig = mobs.spawn("pig", 0.5, 2.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = false;
            pig->path = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
            pig->pathKinds.assign(pig->path.size(), MobPathKind::Walkable);
            pig->pathIndex = 0;
            pig->pathGoal = {2, 0, 0};
            pig->timeLastRecompute = 0;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            level.setBlock(1, 0, 0, *stone);
            level.setBlock(1, 1, 0, *stone);
            mobs.blockUpdated(1, 0, 0, Block::Air, *stone);
            LCHECK(pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 0);
            LCHECK(pathTouches(pig->path, 1, 0, 0));
        }
    }

    // recomputePath only rebuilds when targetPos is set: a path placed by moveTo(Path) leaves targetPos null, so even after the
    // 20-tick gap the path stays as it was, timeLastRecompute is not stamped, and the delayed flag is not cleared.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 47);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->vy = -0.08;
            pig->path = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 0}, {5, 0, 0}, {6, 0, 0}, {7, 0, 0}, {8, 0, 0}, {9, 0, 0}};
            pig->pathKinds.assign(pig->path.size(), MobPathKind::Walkable);
            pig->pathIndex = 3;
            pig->pathGoal = {9, 0, 0};
            pig->hasTargetPos = false;
            pig->timeLastRecompute = 90;
            level.setBlock(4, 0, 0, *stone);
            level.setBlock(4, 1, 0, *stone);
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            mobs.blockUpdated(4, 0, 0, Block::Air, *stone);
            LCHECK(pig->hasDelayedRecomputation);
            in.gameTime = 111;
            mobs.tick(in);
            LCHECK(pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 90);
            LCHECK(pathTouches(pig->path, 4, 0, 0));
        }
    }

    // GroundPathNavigation.canPathToTargetsBelowSurface (TransportItemsBetweenContainers): createPath keeps the raw target block
    // instead of pulling it to the column surface with findSurfacePosition. walkTo(double) takes the raw y through a panic stroll.
    {
        Level level = flatWorld(*stone);
        for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz) level.setBlock(dx, 2, dz, *stone);
        MobsHost host;
        Mobs mobs(host, 53);
        Mob* pig = mobs.spawn("pig", 0.5, 3.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            const int id = pig->id;
            pig->onGround = true;
            pig->setCanPathToTargetsBelowSurface(true);
            pig->panic = 100;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            pig = mobs.find(id);
            LCHECK(pig != nullptr);
            if (pig) {
                LCHECK(!pig->path.empty());
                LCHECK(pig->pathGoal[1] == 3);  // raw target y; the default findSurfacePosition would pull it down to ground y = 0
            }
        }
    }

    // walkToEntity via MeleeAttackGoal keeps the raw target too (player five blocks up over flat ground).
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 59);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        LCHECK(zombie != nullptr);
        if (zombie) {
            zombie->onGround = true;
            zombie->target = 1;
            zombie->setCanPathToTargetsBelowSurface(true);
            MobTick in = makeTick(level);
            in.player = {3.5, 5.5, 0.5};
            in.playerEyeY = 6.62;
            in.playerTargetable = true;
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(!zombie->path.empty());
            LCHECK(zombie->pathGoal[0] == 3 && zombie->pathGoal[1] == 5 && zombie->pathGoal[2] == 0);
        }
    }

    // recomputePath -> createPath(targetPos, reachRange) uses the same flag: targetPos above the ground stays at y = 5.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 61);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->vy = -0.08;
            pig->path = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 0}, {5, 0, 0}, {6, 0, 0}, {7, 0, 0}, {8, 0, 0}, {9, 0, 0}};
            pig->pathKinds.assign(pig->path.size(), MobPathKind::Walkable);
            pig->pathIndex = 3;
            pig->pathGoal = {9, 5, 0};
            pig->hasTargetPos = true;
            pig->timeLastRecompute = 0;
            pig->setCanPathToTargetsBelowSurface(true);
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            level.setBlock(4, 0, 0, *stone);
            level.setBlock(4, 1, 0, *stone);
            mobs.blockUpdated(4, 0, 0, Block::Air, *stone);
            LCHECK(!pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 100);
            LCHECK(pig->pathGoal[0] == 9 && pig->pathGoal[1] == 5 && pig->pathGoal[2] == 0);
        }
    }

    // PathNavigation.createPath returns null before searching when mob.getY() < level.getMinY():
    // walkTo(double) clears the path instead of installing a start-only search result.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 67);
        Mob* pig = mobs.spawn("pig", 0.5, kMinY - 0.25, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->panic = 100;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(pig->path.empty());
        }
    }

    // walkToEntity below the build floor leaves the existing path and speed untouched (createPath returned null).
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 71);
        Mob* creaking = mobs.spawn("creaking", 0.5, kMinY - 0.25, 0.5, true);
        LCHECK(creaking != nullptr);
        if (creaking) {
            creaking->onGround = true;
            creaking->target = 1;
            creaking->path = {{0, 0, 0}};
            creaking->pathKinds = {MobPathKind::Walkable};
            creaking->pathIndex = 0;
            creaking->pathGoal = {2, 0, 0};  // (matches the player target cell: without the y guard createPath would reuse it)
            creaking->hasTargetPos = true;
            creaking->navSpeed = 3.0f;
            MobTick in = makeTick(level);
            in.player = {2.5, -33.5, 0.5};  // (within its 32-block follow range; the column's surface is the cell {2,0,0} it already targets)
            in.playerEyeY = -33.5 + 1.62;
            in.playerTargetable = true;
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(creaking->path.size() == 1 && creaking->path[0][1] == 0);
            LCHECK(creaking->pathGoal[0] == 2);
            LCHECK(std::abs(creaking->navSpeed - 3.0f) < 1.0e-6f);
        }
    }

    // recomputePath below the build floor clears the old path and leaves it empty (createPath returns null).
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 73);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            pig->onGround = true;
            pig->y = kMinY - 0.25;
            pig->path = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 0}, {5, 0, 0}, {6, 0, 0}, {7, 0, 0}, {8, 0, 0}, {9, 0, 0}};
            pig->pathKinds.assign(pig->path.size(), MobPathKind::Walkable);
            pig->pathIndex = 3;
            pig->pathGoal = {9, 0, 0};
            pig->hasTargetPos = true;
            pig->hasDelayedRecomputation = true;
            pig->timeLastRecompute = 0;
            MobTick in = makeTick(level);
            in.gameTime = 150;
            mobs.tick(in);
            LCHECK(!pig->hasDelayedRecomputation);
            LCHECK(pig->timeLastRecompute == 150);
            LCHECK(pig->path.empty());
        }
    }

    // PathFinder.findPath: maxVisitedNodesAdjusted = (int)((float)maxVisitedNodes * maxVisitedNodesMultiplier). A budget of one
    // node expands nothing at 1x and reaches past the start at 10x; a Mob's multiplier feeds the same search.
    {
        Level level = flatWorld(*stone);
        MobPathOptions boostedOptions;
        boostedOptions.maxVisitedNodesMultiplier = 10.0f;
        const MobPathResult boosted = findMobPathDetailed(level, {0, 0, 0}, {3, 0, 0}, 0.6f, 1.8f, 1, false, 3, boostedOptions);
        LCHECK(boosted.cells.size() > 1);
        const MobPathOptions plainOptions;
        const MobPathResult plain = findMobPathDetailed(level, {0, 0, 0}, {3, 0, 0}, 0.6f, 1.8f, 1, false, 3, plainOptions);
        LCHECK(plain.cells.size() == 1);

        MobsHost host;
        Mobs mobs(host, 79);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig) {
            const int id = pig->id;
            pig->onGround = true;
            pig->setMaxVisitedNodesMultiplier(0.01f);  // pig budget 256 -> adjusted 2: one expansion only
            pig->panic = 100;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobs.tick(in);
            pig = mobs.find(id);
            LCHECK(pig != nullptr);
            if (pig) LCHECK(!pig->path.empty() && pig->path.size() <= 2);
        }
        Mobs mobsReset(host, 83);
        Mob* resetPig = mobsReset.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(resetPig != nullptr);
        if (resetPig) {
            const int id = resetPig->id;
            resetPig->onGround = true;
            resetPig->setMaxVisitedNodesMultiplier(0.01f);
            resetPig->resetMaxVisitedNodesMultiplier();
            LCHECK(std::abs(resetPig->maxVisitedNodesMultiplier - 1.0f) < 1.0e-6f);
            resetPig->panic = 100;
            MobTick in = makeTick(level);
            in.gameTime = 100;
            mobsReset.tick(in);
            resetPig = mobsReset.find(id);
            LCHECK(resetPig != nullptr);
            if (resetPig) LCHECK(resetPig->path.size() > 2);
        }
    }

    // createPath reuse requires targetPos: a path placed by moveTo(Path) has matching nodes and pathGoal but no targetPos,
    // so MeleeAttackGoal's createPath must search again and store targetPos instead of reusing the old path.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 89);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        LCHECK(zombie != nullptr);
        if (zombie) {
            zombie->onGround = true;
            zombie->target = 1;
            zombie->path = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 0}};
            zombie->pathKinds.assign(zombie->path.size(), MobPathKind::Walkable);
            zombie->pathIndex = 0;
            zombie->pathGoal = {4, 0, 0};
            zombie->hasTargetPos = false;
            MobTick in = makeTick(level);
            in.player = {4.5, 0.0, 0.5};
            in.playerEyeY = 1.62;
            in.playerTargetable = true;
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(zombie->hasTargetPos);
        }
    }

    // MeleeAttackGoal passes reachRange 0 to createPath(target, 0) and moveTo(target, 0, speed): the path runs onto the target cell itself
    // and targetPos is stored with reachRange 0 (GroundPathNavigation's default reachRange 1 would stop one block short).
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 97);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        LCHECK(zombie != nullptr);
        if (zombie) {
            zombie->onGround = true;
            zombie->target = 1;
            MobTick in = makeTick(level);
            in.player = {3.5, 0.0, 0.5};
            in.playerEyeY = 1.62;
            in.playerTargetable = true;
            in.gameTime = 100;
            mobs.tick(in);
            LCHECK(!zombie->path.empty());
            if (!zombie->path.empty()) {
                LCHECK(zombie->path.back()[0] == 3 && zombie->path.back()[1] == 0 && zombie->path.back()[2] == 0);
                LCHECK(zombie->pathGoal[0] == 3);
            }
            LCHECK(zombie->reachRange == 0);
            // The goal's own repath (MeleeAttackGoal.tick -> moveTo(target, 0, speed)) reaches the moved target cell exactly as well.
            in.player = {5.5, 0.0, 0.5};
            zombie->onGround = true;  // (a freshly spawned body clears onGround on its first gravity step)
            mobs.tick(in);
            if (!zombie->path.empty()) {
                LCHECK(zombie->path.back()[0] == 5 && zombie->path.back()[1] == 0 && zombie->path.back()[2] == 0);
                LCHECK(zombie->pathGoal[0] == 5);
            }
            LCHECK(zombie->reachRange == 0);
        }
    }

    // PathNavigation.moveTo(Path) compares node coordinates only (Path.sameAs): a fresh path with the same nodes as the current one keeps the
    // existing path object, so nextNodeIndex and the stuck-check origin survive, while createPath still stores the new targetPos/reachRange.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 103);
        Mob* spawnedPig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(spawnedPig != nullptr);
        if (spawnedPig) {
            const int pigId = spawnedPig->id;
            Mob* spawnedPartner = mobs.spawn("pig", 4.5, 6.5, 0.5, true);
            LCHECK(spawnedPartner != nullptr);
            if (spawnedPartner) {
                const int partnerId = spawnedPartner->id;
                Mob* pig = mobs.find(pigId);
                Mob* partner = mobs.find(partnerId);
                LCHECK(pig != nullptr && partner != nullptr);
                if (pig && partner) {
                    pig->onGround = true;
                    pig->setCanPathToTargetsBelowSurface(true);  // (raw targetPos: (4,6,0) then (4,7,0))
                    pig->love = 600;
                    pig->breedPartner = partnerId;
                    pig->breedLoveTime = 0;
                    partner->love = 600;
                    partner->breedPartner = pigId;
                }
                MobTick in = makeTick(level);
                in.gameTime = 100;
                mobs.tick(in);
                pig = mobs.find(pigId);
                partner = mobs.find(partnerId);
                LCHECK(pig != nullptr && partner != nullptr);
                if (pig && partner) {
                    LCHECK(pig->path.size() >= 3);
                    LCHECK(pig->pathGoal[0] == 4 && pig->pathGoal[1] == 6 && pig->pathGoal[2] == 0);
                    LCHECK(pig->pathIndex == 1);
                    pig->pathIndex = 2;  // (nextNodeIndex mid-path, still live)
                    pig->lastStuckCheck = 5;
                    pig->lastStuckCheckX = 11.0;
                    pig->lastStuckCheckY = 12.0;
                    pig->lastStuckCheckZ = 13.0;
                    partner->x = 4.5;
                    partner->y = 7.5;
                    partner->z = 0.5;
                    partner->vx = partner->vy = partner->vz = 0.0;
                    pig->onGround = true;
                    in.gameTime = 101;
                    mobs.tick(in);
                    pig = mobs.find(pigId);
                    LCHECK(pig != nullptr);
                    if (pig) {
                        LCHECK(pig->pathGoal[0] == 4 && pig->pathGoal[1] == 7 && pig->pathGoal[2] == 0);
                        LCHECK(pig->pathIndex == 2);
                        LCHECK(pig->lastStuckCheck == 5);
                        LCHECK(pig->lastStuckCheckX == 11.0 && pig->lastStuckCheckY == 12.0 && pig->lastStuckCheckZ == 13.0);
                    }
                }
            }
        }
    }

    // The same node comparison when the stored path is already done: sameAs keeps the old done path (isDone -> moveTo returns false), so
    // neither the path index nor the speed modifier changes, even though createPath stored the new targetPos and reset the timeout.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 107);
        Mob* spawnedPig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(spawnedPig != nullptr);
        if (spawnedPig) {
            const int pigId = spawnedPig->id;
            Mob* spawnedPartner = mobs.spawn("pig", 4.5, 6.5, 0.5, true);
            LCHECK(spawnedPartner != nullptr);
            if (spawnedPartner) {
                const int partnerId = spawnedPartner->id;
                Mob* pig = mobs.find(pigId);
                Mob* partner = mobs.find(partnerId);
                LCHECK(pig != nullptr && partner != nullptr);
                if (pig && partner) {
                    pig->onGround = true;
                    pig->setCanPathToTargetsBelowSurface(true);
                    pig->love = 600;
                    pig->breedPartner = partnerId;
                    pig->breedLoveTime = 0;
                    partner->love = 600;
                    partner->breedPartner = pigId;
                    MobTick in = makeTick(level);
                    in.gameTime = 100;
                    mobs.tick(in);
                    pig = mobs.find(pigId);
                    LCHECK(pig != nullptr);
                    if (pig) {
                        LCHECK(pig->path.size() >= 3);
                        LCHECK(pig->pathGoal[0] == 4 && pig->pathGoal[1] == 6 && pig->pathGoal[2] == 0);
                        const std::size_t nodes = pig->path.size();
                        pig->pathIndex = nodes;  // (done)
                        pig->navSpeed = 3.0f;
                        pig->lastStuckCheck = 5;
                        partner = mobs.find(partnerId);
                        LCHECK(partner != nullptr);
                        if (partner) {
                            partner->x = 4.5;
                            partner->y = 7.5;
                            partner->z = 0.5;
                            partner->vx = partner->vy = partner->vz = 0.0;
                        }
                        pig->onGround = true;
                        in.gameTime = 101;
                        mobs.tick(in);
                        pig = mobs.find(pigId);
                        LCHECK(pig != nullptr);
                        if (pig) {
                            LCHECK(pig->pathGoal[0] == 4 && pig->pathGoal[1] == 7 && pig->pathGoal[2] == 0);
                            LCHECK(pig->pathIndex == nodes);
                            LCHECK(std::abs(pig->navSpeed - 3.0f) < 1.0e-6f);
                            LCHECK(pig->timeoutTimer == 0);
                        }
                    }
                }
            }
        }
    }
}

// A creeper within three blocks swells: thirty ticks (a second and a half) of fuse, then the blast — once, and it is gone. The blast hurts the player as Explosion does.
void testMobCreeper() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    const Level level = flatWorld(*stone);
    auto blasts = std::make_shared<int>(0);
    auto hurt = std::make_shared<float>(0.0f);
    MobsHost host;
    host.explode = [blasts](double, double, double, float) { ++*blasts; };
    host.hurtPlayer = [hurt](float amount, double, double, float) { *hurt = amount; };
    Mobs mobs(std::move(host), 3);
    Mob* creeper = mobs.spawn("creeper", 0.5, 0.0, 0.5, false);
    LCHECK(creeper != nullptr);
    if (creeper == nullptr) return;
    const int id = creeper->id;
    MobTick in;
    in.level = &level;
    in.player = {3.0, 0.0, 0.5};  // two and a half blocks: inside the three the fuse needs
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dayTime = 18000;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    int wentOff = -1;
    for (int t = 1; t <= 40; ++t) {
        mobs.tick(in);
        if (*blasts > 0) {
            wentOff = t;
            break;
        }
        LCHECK(mobs.find(id) != nullptr);
    }
    std::printf("  a creeper two and a half blocks off went off on tick %d, for %.1f\n", wentOff, static_cast<double>(*hurt));
    LCHECK(wentOff == 30);  // (the fuse starts at 0 and goes off as it reaches 30)
    LCHECK(*hurt > 5.0f);
    LCHECK(mobs.find(id) == nullptr);  // (gone at once: no drops, no death animation)
    for (int t = 0; t < 20; ++t) mobs.tick(in);
    LCHECK(*blasts == 1);
}

// A zombie after a player who stands on a one-block ledge: it walks to the step, jumps it (a step of 0.6 cannot climb a whole block) and strikes when it is in reach.
void testMobChase() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    for (int z = -6; z <= 6; ++z) {
        for (int x = 3; x <= 12; ++x) level.setBlock(x, 0, z, *stone);
    }
    auto hits = std::make_shared<int>(0);
    MobsHost host;
    host.hurtPlayer = [hits](float, double, double, float) { ++*hits; };
    Mobs mobs(std::move(host), 5);
    Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, false);
    LCHECK(zombie != nullptr);
    if (zombie == nullptr) return;
    const int id = zombie->id;
    MobTick in;
    in.level = &level;
    in.player = {8.5, 1.0, 0.5};
    in.playerEyeY = 2.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dayTime = 18000;
    in.spawnMobs = false;
    in.spawnMonsters = false;
    int climbed = -1;
    for (int t = 1; t <= 400; ++t) {
        mobs.tick(in);
        const Mob* m = mobs.find(id);
        if (m == nullptr) break;
        if (climbed < 0 && m->y > 0.9) climbed = t;
        if (*hits > 0) break;
    }
    std::printf("  a zombie climbed the ledge on tick %d and hit the player %d time(s)\n", climbed, *hits);
    LCHECK(climbed > 0);
    LCHECK(*hits > 0);
}
