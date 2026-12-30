// The particle engine's tick maths (render/particle_system.hpp): gravity and drag, the lifetime, where a particle lands, the animation frames, the light, and the hard cap
// that keeps a runaway burst from taking the client down. Also the per-particle physics a mod or an emitter asks for (a hover, a bounce, a curve over its life, a pull
// that turns it into an orbit), the emitters that keep putting particles out (render/particle_emitters.hpp) and the batch that puts a burst at many places at once. No
// world, no assets and no graphics card: the engine is given particles made by hand and asked what became of them.
#include "falcon/render/particle_system.hpp"
#include "falcon/render/particle_emitters.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/melee.hpp"
#include "test_logic.hpp"

#include <cmath>
#include <memory>

namespace {

bool near(double a, double b, double tolerance = 1.0e-9) { return std::fabs(a - b) <= tolerance; }

// A particle with no picture of its own: the tick maths does not care, but the pool's render lists skip one with nothing to draw (sheet -1 and layer -1),
// so these carry a block layer they never use here.
falcon::Particle makeParticle(double x, double y, double z) {
    falcon::Particle p;
    p.x = p.px = x;
    p.y = p.py = y;
    p.z = p.pz = z;
    p.layer = 0;
    return p;
}

// A world with one block at (0, 63, 0): the floor the landing and the bouncing are tried on (as the landing test below builds it).
falcon::Level floorLevel() {
    falcon::Level level;
    auto chunk = std::make_shared<falcon::Chunk>();
    falcon::SectionBuilder builder;  // (section 7 of a chunk is the world's y 48..63)
    builder.set(0, 15, 0, static_cast<falcon::Block>(1));
    chunk->sections[7] = builder.build();
    level.putChunk(falcon::ChunkPos{0, 0}, chunk);
    return level;
}

}  // namespace

void testParticles() {
    using namespace falcon;

    // Particle.tick over one tick: gravity comes off the fall, the position moves by the speed it has, then friction comes off all three. (The game's own numbers:
    // 0.04 a tick down, 0.98 of the speed left each tick.)
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 10.0, 0.0);
        p.vx = 0.5;
        p.vy = 0.0;
        p.vz = -0.25;
        engine.add(p);
        LCHECK(engine.count() == 1);
        engine.tick(nullptr);
        const Particle& after = engine.particles().front();
        LCHECK(near(after.x, 0.5) && near(after.z, -0.25));
        LCHECK(near(after.y, 10.0 - 0.04, 1.0e-9));  // (it had no speed down, and gravity gave it one before the move)
        LCHECK(near(after.vx, 0.5 * 0.98, 1.0e-6));
        LCHECK(near(after.vy, -0.04 * 0.98, 1.0e-6));  // (gravity, then the friction on what it left)
        LCHECK(near(after.age, 1.0));
        LCHECK(near(after.px, 0.0) && near(after.py, 10.0) && near(after.pz, 0.0));  // ("where it was", for the frame drawn between the ticks)
    }

    // A second tick: the fall is faster by another 0.04, and the speed keeps 0.98 of itself.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 10.0, 0.0);
        engine.add(p);
        for (int i = 0; i < 2; ++i) engine.tick(nullptr);
        LCHECK(near(engine.particles().front().vy, (-0.04 * 0.98 - 0.04) * 0.98, 1.0e-9));
    }

    // The lifetime: a particle lives its ticks and then is gone, and the pool does not grow when they die.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 3.0;
        p.gravity = 0.0f;
        engine.add(p);
        engine.tick(nullptr);
        engine.tick(nullptr);
        LCHECK(engine.count() == 1);
        engine.tick(nullptr);
        LCHECK(engine.count() == 0);  // (the tick that takes it to its lifetime takes it out of the pool)
    }

    // The animation: the frames of the set in order, one a tick (SingleQuadParticle.setSpriteFromAge), round and round while it lives.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 100.0;
        p.gravity = 0.0f;
        p.frameCount = 4;  // (what a set of four sprites, or a picture of four frames, would give it)
        engine.add(p);
        LCHECK(engine.particles().front().frame == 0);
        engine.tick(nullptr);
        LCHECK(engine.particles().front().frame == 1);
        engine.tick(nullptr);
        engine.tick(nullptr);
        LCHECK(engine.particles().front().frame == 3);
        engine.tick(nullptr);
        LCHECK(engine.particles().front().frame == 0);  // (round again)
    }
    // ... and a set of one frame, or none at all, never moves.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 100.0;
        p.gravity = 0.0f;
        engine.add(p);
        for (int i = 0; i < 5; ++i) engine.tick(nullptr);
        LCHECK(engine.particles().front().frame == 0 && engine.particles().front().frameCount == 1);
    }

    // The hard cap: a burst larger than the engine may hold is cut down as it is added, oldest first, so the memory and the drawing stay bounded.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 1000.0;
        p.gravity = 0.0f;
        const std::size_t over = ParticleSystem::kMaxParticles + 250;
        for (std::size_t i = 0; i < over; ++i) {
            p.x = p.px = static_cast<double>(i);
            engine.add(p);
        }
        LCHECK(engine.count() == ParticleSystem::kMaxParticles);
        LCHECK(engine.dropped() == over - ParticleSystem::kMaxParticles);
        // (the ones that were kept are the newest: the first of them is the one that was added 250 from the end)
        LCHECK(near(engine.particles().front().x, 250.0));
    }

    // Where it lands: over a block it is put back on top of it and stops falling, and the rest of its flight is slowed to 70% (Particle.tick's onGround damping).
    {
        Level level;
        auto chunk = std::make_shared<Chunk>();
        SectionBuilder builder;                                        // (section 7 of a chunk is the world's y 48..63)
        builder.set(0, 15, 0, static_cast<Block>(1));                  // (the block at world (0, 63, 0): any block that is not air)
        chunk->sections[7] = builder.build();
        level.putChunk(ChunkPos{0, 0}, chunk);
        ParticleSystem engine;
        Particle p = makeParticle(0.5, 64.15, 0.5);
        p.vx = 0.1;
        p.vy = -0.5;
        p.gravity = 0.04f;
        p.collide = true;
        engine.add(p);
        engine.tick(&level);
        const Particle& landed = engine.particles().front();
        LCHECK(near(landed.y, 64.0, 1.0e-6));  // (the bottom of its 0.2 box on the top of the block at y 63)
        LCHECK(landed.onGround);
        LCHECK(near(landed.vx, 0.1 * 0.98 * 0.7, 1.0e-6));  // (friction 0.98 first, then the 0.7 of a particle on the ground)
        LCHECK(near(landed.vy, (-0.5 - 0.04) * 0.98, 1.0e-6));  // (the game leaves the fall in yd; the next tick stops it for good)
        LCHECK(!landed.stoppedByCollision);
        engine.tick(&level);
        const Particle& resting = engine.particles().front();
        LCHECK(near(resting.y, 64.0, 1.0e-6) && resting.onGround && resting.stoppedByCollision);
        LCHECK(level.block(0, 63, 0) != Block::Air);  // (the world is really there)
    }

    // And over nothing it keeps falling: no block under it means nothing to land on.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.5, 63.9, 0.5);
        p.vy = -0.5;
        p.collide = true;
        engine.add(p);
        engine.tick(nullptr);
        LCHECK(!engine.particles().front().onGround);
        LCHECK(engine.particles().front().y < 63.9);
    }

    // The bits of a broken block (ClientLevel.addDestroyBlockEffect + TerrainParticle): one for every quarter-block cell of the shape's boxes (a full cube
    // is 4 x 4 x 4, 64), out of the block's own picture at a point a quarter of it wide drawn at random (and mirrored in U), dimmed to 0.6 times the tint, each
    // given the game's Particle scatter (the cell's offset from the middle plus a random +/-0.4, made a unit vector and given a speed of
    // (nextFloat + nextFloat + 1) * 0.15 * 0.4, then 0.1 up), a random size from 0.05 to 0.1, and an integer life of 4 / (nextFloat * 0.9 + 0.1) ticks.
    {
        ParticleSystem engine;
        const std::vector<Aabb> cube = {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}};
        LCHECK(engine.spawnTerrainParticles(10, 20, 30, 7, 0xFFFFFFu, cube) == 64);
        LCHECK(engine.count() == 64);
        bool cells = true, moving = true, tinted = true, lived = true, sized = true, uvs = true, gravityOk = true;
        for (const Particle& p : engine.particles()) {
            // The cell middle: 1/8, 3/8, 5/8, 7/8 of the block on every axis.
            for (const double off : {p.x - 10.0, p.y - 20.0, p.z - 30.0}) {
                const double eighths = off * 8.0;
                if (std::fabs(eighths - std::round(eighths)) > 1.0e-9 || (static_cast<int>(std::lround(eighths)) & 1) == 0) cells = false;
            }
            // The scatter: the length of (vx, vy - 0.1, vz) is the speed picked for it, between 0.06 and 0.18.
            const double speed = std::sqrt(p.vx * p.vx + (p.vy - 0.1) * (p.vy - 0.1) + p.vz * p.vz);
            if (speed < 0.059 || speed > 0.181) moving = false;
            if (!p.collide || p.gameGravity != 1.0f || p.drag != 0.98f) gravityOk = false;
            if (p.color[0] != 0.6f || p.color[1] != 0.6f || p.color[2] != 0.6f) tinted = false;
            if (p.layer != 7 || p.sheet >= 0) tinted = false;
            if (p.lifetime < 4.0 || p.lifetime > 40.0 || p.lifetime != std::floor(p.lifetime)) lived = false;
            if (p.size < 0.05f - 1.0e-6f || p.size > 0.1f + 1.0e-6f) sized = false;
            if (p.texU < 0.0f || p.texU >= 3.0f || p.texV < 0.0f || p.texV >= 3.0f) uvs = false;
        }
        LCHECK(cells && moving && tinted && lived && sized && uvs && gravityOk);
        // The shape decides the count: a slab is 4 x 2 x 4, a torch-sized post at least 2 x 3 x 2, nothing for no boxes.
        LCHECK(engine.spawnTerrainParticles(0, 0, 0, 0, 0xFFFFFFu, {{0.0, 0.0, 0.0, 1.0, 0.5, 1.0}}) == 32);
        LCHECK(engine.spawnTerrainParticles(0, 0, 0, 0, 0xFFFFFFu, {{0.375, 0.0, 0.375, 0.625, 0.625, 0.625}}) == 12);
        LCHECK(engine.spawnTerrainParticles(0, 0, 0, 0, 0xFFFFFFu, {}) == 0);
        // The tint multiplies the 0.6 dim by its channels (0xFF8040: red full, green 128/255, blue 64/255).
        ParticleSystem tintedEngine;
        LCHECK(tintedEngine.spawnTerrainParticles(0, 0, 0, 0, 0xFF8040u, {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}}) == 64);
        const Particle& t = tintedEngine.particles().front();
        LCHECK(near(t.color[0], 0.6f, 1.0e-6) && near(t.color[1], 0.6f * 128.0f / 255.0f, 1.0e-6) && near(t.color[2], 0.6f * 64.0f / 255.0f, 1.0e-6));
    }

    // particles/<name>.json: the sprite ids, in the order the file lists them (an animation is a list of them), and nothing for a file that is not one.
    {
        const std::vector<std::string> flame = parseParticleTextureList(R"({"textures": ["minecraft:flame"]})");
        LCHECK(flame.size() == 1 && flame[0] == "minecraft:flame");
        const std::vector<std::string> smoke = parseParticleTextureList(R"({"textures": ["minecraft:generic_7", "minecraft:generic_6"]})");
        LCHECK(smoke.size() == 2 && smoke[0] == "minecraft:generic_7" && smoke[1] == "minecraft:generic_6");
        LCHECK(parseParticleTextureList("").empty());
        LCHECK(parseParticleTextureList("{}").empty());
        LCHECK(parseParticleTextureList("[1, 2]").empty());
        LCHECK(parseParticleTextureList(R"({"textures": [1, 2]})").empty());
    }

    // A burst of a name this build has no assets for is nothing at all, not a crash: the engine is asked for sprites it cannot have.
    {
        ParticleSystem engine;
        LCHECK(engine.spawn("no_such_particle", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 10, 0.0f, 0.0f, 1.0f, 0.1f, {1.0f, 1.0f, 1.0f}, true) == 0);
        LCHECK(engine.count() == 0);
        LCHECK(!engine.hasSprites("no_such_particle"));
    }
}

// The per-particle physics a caller can ask for (ParticleBurst's own fields): a particle that hovers instead of falling, one that hops off what it lands on,
// one that goes through it, the size and the opacity curves over a life, and the pull that turns a straight flight into an orbit.
void testParticlePhysics() {
    using namespace falcon;

    // A hover: no gravity and nothing taken off its speed, and after two seconds it is exactly where it was put (what a vortex or a beam needs).
    {
        ParticleSystem engine;
        Particle p = makeParticle(3.0, 10.0, -4.0);
        p.gravity = 0.0f;
        p.drag = 1.0f;
        p.lifetime = 1000.0;
        engine.add(p);
        for (int i = 0; i < 40; ++i) engine.tick(nullptr);
        const Particle& after = engine.particles().front();
        LCHECK(after.y == 10.0 && after.x == 3.0 && after.z == -4.0);
        LCHECK(after.vy == 0.0 && after.age == 40.0);
    }

    // A landing without a bounce: it stops on the floor and keeps 70% of its sideways speed (the game's own particles, unchanged).
    {
        Level level = floorLevel();
        ParticleSystem engine;
        Particle p = makeParticle(0.5, 64.15, 0.5);
        p.vx = 0.1;
        p.vy = -0.5;
        p.collide = true;
        p.bounce = 0.0f;
        engine.add(p);
        engine.tick(&level);
        const Particle& stopped = engine.particles().front();
        LCHECK(near(stopped.y, 64.0, 1.0e-6) && stopped.onGround);
        LCHECK(near(stopped.vy, (-0.5 - 0.04) * 0.98, 1.0e-6));  // (the fall stays in yd; the next tick's move stops it there)
    }

    // With a bounce it does not stop: it comes back up off the floor, and it is not "on the ground". The bounce reflects the speed it arrives with (this
    // tick's gravity already taken off, as Particle.tick takes gravity off before it moves), and the tick's own drag comes off what is left, as it does for
    // every particle: 0.5 up, minus 0.04 of gravity, halved by the bounce, then 0.98.
    {
        Level level = floorLevel();
        ParticleSystem engine;
        Particle p = makeParticle(0.5, 64.15, 0.5);
        p.vy = -0.5;
        p.collide = true;
        p.bounce = 0.5f;
        engine.add(p);
        engine.tick(&level);
        const Particle& hopped = engine.particles().front();
        LCHECK(!hopped.onGround && !hopped.stoppedByCollision);
        LCHECK(hopped.vy > 0.0);
        LCHECK(near(hopped.vy, (0.5 + 0.04) * 0.5 * 0.98, 1.0e-6));
        LCHECK(near(hopped.y, 64.0, 1.0e-6));  // (it hops from the top of the block it hit)
        // ... and the tick after it is on its way up.
        const double up = hopped.y;
        engine.tick(&level);
        LCHECK(engine.particles().front().y > up);
    }

    // A particle that is not asked to collide falls straight through a floor: the flag is what makes the difference.
    {
        Level level = floorLevel();
        ParticleSystem engine;
        Particle p = makeParticle(0.5, 63.9, 0.5);
        p.vy = -0.5;
        p.collide = false;
        engine.add(p);
        engine.tick(&level);
        LCHECK(!engine.particles().front().onGround);
        LCHECK(engine.particles().front().y < 63.9);
    }

    // The curves over a life: the same size and opacity throughout (the default, and what every particle did before), down steadily, down late, or in and out.
    {
        LCHECK(Particle::lifeFactor(Particle::Curve::Constant, 0.0) == 1.0f);
        LCHECK(Particle::lifeFactor(Particle::Curve::Constant, 0.5) == 1.0f);
        LCHECK(Particle::lifeFactor(Particle::Curve::Constant, 1.0) == 1.0f);
        LCHECK(near(Particle::lifeFactor(Particle::Curve::Linear, 0.0), 1.0));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::Linear, 0.5), 0.5));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::Linear, 1.0), 0.0));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::Ease, 0.5), 0.75));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::Ease, 1.0), 0.0));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::FadeInOut, 0.0), 0.0));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::FadeInOut, 0.1), 0.5));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::FadeInOut, 0.2), 1.0));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::FadeInOut, 0.6), 0.5));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::FadeInOut, 1.0), 0.0));
        LCHECK(near(Particle::lifeFactor(Particle::Curve::Linear, -3.0), 1.0));  // (a tick can be asked about past either end: it is clamped)
        LCHECK(near(Particle::lifeFactor(Particle::Curve::Linear, 4.0), 0.0));
        // Half way through its life, a particle shrinks to half its size and fades to the second half of a fade-in-out.
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.gravity = 0.0f;
        p.lifetime = 10.0;
        p.sizeCurve = Particle::Curve::Linear;
        p.alphaCurve = Particle::Curve::FadeInOut;
        engine.add(p);
        for (int i = 0; i < 5; ++i) engine.tick(nullptr);
        LCHECK(near(engine.particles().front().sizeFactor(), 0.5, 1.0e-6));
        LCHECK(near(engine.particles().front().alphaFactor(), 0.625, 1.0e-6));
    }

    // The pull: a particle given a sideways speed and a pull towards a point goes round it instead of flying off in a straight line.
    {
        ParticleSystem engine;
        Particle pulled = makeParticle(2.0, 10.0, 0.0);  // two blocks out on +x
        pulled.gravity = 0.0f;
        pulled.drag = 1.0f;  // (a hover: the pull is the only thing acting on it)
        pulled.vz = 0.1;
        pulled.pull = 0.005f;
        pulled.ox = 0.0;
        pulled.oy = 10.0;
        pulled.oz = 0.0;
        pulled.lifetime = 1000.0;
        engine.add(pulled);
        Particle straight = pulled;
        straight.pull = 0.0f;
        straight.x = straight.px = 8.0;  // (well clear of the first one, going the same way)
        engine.add(straight);
        for (int i = 0; i < 40; ++i) engine.tick(nullptr);
        const Particle& round = engine.particles()[0];
        const Particle& away = engine.particles()[1];
        const double radius = std::sqrt(round.x * round.x + (round.y - 10.0) * (round.y - 10.0) + round.z * round.z);
        const double flew = std::sqrt(away.x * away.x + (away.y - 10.0) * (away.y - 10.0) + away.z * away.z);
        LCHECK(radius > 1.0 && radius < 3.5);  // (it stays round the point it was given)
        LCHECK(flew > 3.5);                    // (without the pull the same speed takes it away in a straight line)
        LCHECK(near(round.y, 10.0));           // (the pull has no way to lift it: it acts in the plane of the turn)
    }
}

// The batch: one call puts a burst at many places at once (what a mod with hundreds of them needs, and the mod ABI behind it).
void testParticleBatch() {
    using namespace falcon;

    // Fifty places, two particles each, one call, and every particle within the spread of its own place - and the tint of the place it belongs to.
    {
        ParticleSystem engine;
        ParticleBurst burst;
        burst.layer = 0;  // (a block picture, so a test needs no assets)
        burst.count = 2;
        burst.spread = 0.25f;
        burst.lifetime = 1.0f;
        std::vector<ParticlePlace> places;
        for (int i = 0; i < 50; ++i) places.push_back({static_cast<double>(i) * 4.0, 64.0, 0.0, {1.0f, 1.0f, 1.0f}});
        places[0].colour = {1.0f, 0.0f, 0.0f};
        LCHECK(engine.spawnBatch(burst, places) == 100);
        LCHECK(engine.count() == 100);
        bool inside = true, sized = true;
        int red = 0;
        for (const Particle& p : engine.particles()) {
            const double nearest = std::round(p.x / 4.0) * 4.0;
            if (std::fabs(p.x - nearest) > 0.2500001 || std::fabs(p.y - 64.0) > 0.2500001 || std::fabs(p.z) > 0.2500001) inside = false;
            if (p.color[0] == 1.0f && p.color[1] == 0.0f && p.color[2] == 0.0f) ++red;
            if (p.size != 0.1f || p.layer != 0 || p.sheet >= 0) sized = false;
        }
        LCHECK(inside);
        LCHECK(sized);
        LCHECK(red == 2);  // (the one place that asked for red got its two)
    }

    // Everything a burst can say reaches the particles: how they move, how long they live, how they shrink and fade, how they blend.
    {
        ParticleSystem engine;
        ParticleBurst burst;
        burst.layer = 3;
        burst.count = 4;
        burst.lifetime = 2.0f;  // seconds
        burst.size = 0.2f;
        burst.alpha = 0.5f;
        burst.gravity = 0.0f;
        burst.drag = 1.0f;
        burst.groundDrag = 0.5f;
        burst.bounce = 0.25f;
        burst.collide = true;
        burst.sizeCurve = Particle::Curve::Linear;
        burst.alphaCurve = Particle::Curve::FadeInOut;
        burst.blend = Particle::Blend::Additive;
        burst.facing = Particle::Facing::Flat;
        LCHECK(engine.spawn(burst) == 4);
        for (const Particle& p : engine.particles()) {
            LCHECK(p.lifetime == 40.0);
            LCHECK(p.size == 0.2f && p.layer == 3);
            LCHECK(p.alpha == 0.5f);
            LCHECK(p.gravity == 0.0f && p.drag == 1.0f && p.restDrag == 0.5f && p.bounce == 0.25f && p.collide);
            LCHECK(p.sizeCurve == Particle::Curve::Linear && p.alphaCurve == Particle::Curve::FadeInOut);
            LCHECK(p.blend == Particle::Blend::Additive && p.facing == Particle::Facing::Flat);
        }
        // (and a burst with no picture at all is still nothing)
        ParticleBurst nameless;
        nameless.count = 5;
        LCHECK(engine.spawn(nameless) == 0);  // (an empty name: this build's assets have no such particle)
    }
}

// The emitters (render/particle_emitters.hpp): the rate a tick over time, each shape, each motion, the ramp of the colour over the emitter's life, the anchor that
// follows the player, the duration that ends it, and the counter that says how many of its particles the pool's cap threw away.
// GustParticle and GustSeedParticle (GustParticle.java, GustSeedParticle.java, ParticleTypes overrideLimiter flags): the wind wisps and the
// invisible seeds that put them out. No assets are loaded here, so a gust is made without a picture (the pool keeps it for the tick maths; the
// renderer has nothing to draw) and the seeds need no picture at all.
void testGustParticles() {
    using namespace falcon;

    // gust: still, full bright, 12 + nextInt(4) ticks through the 12 sprites, quad size 1.0.
    {
        ParticleSystem engine;
        LCHECK(engine.spawnNamed("gust", 4.0, 5.0, 6.0, 0.3, -0.2, 0.1) == 1);
        LCHECK(engine.count() == 1);
        const Particle& g = engine.particles().front();
        LCHECK(g.sheet < 0 && g.layer < 0);  // (no assets here: kept as a no-picture particle, never drawn)
        LCHECK(g.size == 1.0f);
        LCHECK(g.lifetime >= 12.0 && g.lifetime <= 15.0 && g.lifetime == static_cast<int>(g.lifetime));
        LCHECK(g.vx == 0.0 && g.vy == 0.0 && g.vz == 0.0);
        LCHECK(g.fullBright && g.lifeFrames && !g.collide);
        LCHECK(g.frameCount == 12 && g.frame == 0);
        const int life = static_cast<int>(g.lifetime);
        for (int tick = 1; tick <= 15; ++tick) {
            engine.tick(nullptr);
            if (tick >= life) {
                LCHECK(engine.count() == 0);
                continue;
            }
            const Particle& now = engine.particles().front();
            LCHECK(now.x == 4.0 && now.y == 5.0 && now.z == 6.0);  // (GustParticle.tick only ages and steps the sprite)
            LCHECK(now.age == static_cast<double>(tick));
            LCHECK(now.frame == (tick * (now.frameCount - 1)) / life);
        }
    }
    // small_gust: the same, scaled to 0.15 and seven sprites.
    {
        ParticleSystem engine;
        LCHECK(engine.spawnNamed("small_gust", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0) == 1);
        const Particle& g = engine.particles().front();
        LCHECK(near(g.size, 0.15f, 1.0e-6));
        LCHECK(g.frameCount == 7 && g.fullBright && g.lifeFrames && !g.collide);
        LCHECK(g.vx == 0.0 && g.vy == 0.0 && g.vz == 0.0);
        LCHECK(g.lifetime >= 12.0 && g.lifetime <= 15.0);
    }
    // ParticleTypes.GUST and the two emitters override the limiter (true); SMALL_GUST does not (false).
    {
        ParticleSystem engine;
        engine.setSpawnPolicy([](double, double, double) { return false; });
        LCHECK(engine.spawnNamed("gust", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0) == 1);
        LCHECK(engine.spawnNamed("small_gust", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0) == 0);
        LCHECK(engine.spawnNamed("small_gust", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, true) == 1);
        LCHECK(engine.spawnNamed("gust_emitter_large", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0) == 1);
        LCHECK(engine.spawnNamed("gust_emitter_small", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0) == 1);
        LCHECK(engine.count() == 4);
    }
    // gust_emitter_large: (scale 3.0, lifetime 7, delay 0) -> 3 gust particles every tick for 7 ticks = 21, then gone.
    {
        ParticleSystem engine;
        LCHECK(engine.spawnNamed("gust_emitter_large", 10.0, 20.0, 30.0, 0.0, 0.0, 0.0) == 1);
        const Particle& seed = engine.particles().front();
        LCHECK(seed.sheet < 0 && seed.layer < 0 && seed.alive());
        LCHECK(seed.lifetime == 7.0);
        for (int tick = 1; tick <= 7; ++tick) {
            engine.tick(nullptr);
            LCHECK(engine.count() == (tick < 7 ? 1u : 0u) + static_cast<std::size_t>(tick) * 3u);
        }
        LCHECK(engine.count() == 21);
        for (const Particle& p : engine.particles()) {
            LCHECK(p.sheet < 0 && p.layer < 0);
            LCHECK(p.x >= 7.0 && p.x <= 13.0 && p.y >= 17.0 && p.y <= 23.0 && p.z >= 27.0 && p.z <= 33.0);
            LCHECK(p.vx == 0.0 && p.vy == 0.0 && p.vz == 0.0);
            LCHECK(p.frameCount == 12 && p.size == 1.0f);
        }
        engine.tick(nullptr);
        LCHECK(engine.count() == 21);  // (none of the children has reached its 12..15 tick life yet)
    }
    // gust_emitter_small: (scale 1.0, lifetime 3, delay 2) -> emits at age 0 only: 3 gust particles, nothing at ages 1 and 2, removed at 3.
    {
        ParticleSystem engine;
        LCHECK(engine.spawnNamed("gust_emitter_small", 0.0, 64.0, 0.0, 0.0, 0.0, 0.0) == 1);
        LCHECK(engine.particles().front().lifetime == 3.0);
        engine.tick(nullptr);
        LCHECK(engine.count() == 4);  // seed + 3 gust
        engine.tick(nullptr);
        LCHECK(engine.count() == 4);  // no emission at age 1
        engine.tick(nullptr);
        LCHECK(engine.count() == 3);  // seed gone after its third tick, still no emission at age 2
        for (const Particle& p : engine.particles()) {
            LCHECK(p.x >= -1.0 && p.x <= 1.0 && p.y >= 63.0 && p.y <= 65.0 && p.z >= -1.0 && p.z <= 1.0);
            LCHECK(p.frameCount == 12);
        }
        LCHECK(engine.spawnNamed("gust_emitter_small", 0.0, 64.0, 0.0, 0.0, 0.0, 0.0) == 1);
        LCHECK(engine.count() == 4);
        engine.clear();
        LCHECK(engine.count() == 0);
    }
}

// ParticleUtils.spawnSmashAttackParticles (level event 2013, the mace's smash) and TerrainParticle.DustPillarProvider: the block's centre half a
// block up is the origin; the first loop (data / 3) is the dusty pillar, the second (data / 1.5) a ring 3.5 blocks out one radian at a time;
// each particle is a bit of the block's picture with its speed replaced by the Gaussian draws, x/z over 30 and y the burst's own y speed plus
// the vertical Gaussian over 2, and a lifetime of 20 + nextInt(20).
void testSmashParticles() {
    using namespace falcon;
    const SmashAttackBurst burst = smashAttackBurst(10, 63, -4, 750);
    LCHECK(near(burst.x, 10.5) && near(burst.y, 64.0) && near(burst.z, -3.5));
    LCHECK(burst.pillarCount == 250 && burst.ringCount == 500);
    // The loops test `(float)i < (float)data / n`, so a count that does not divide evenly rounds up.
    LCHECK(smashAttackBurst(0, 0, 0, 0).pillarCount == 0 && smashAttackBurst(0, 0, 0, 0).ringCount == 0);
    LCHECK(smashAttackBurst(0, 0, 0, 1).pillarCount == 1 && smashAttackBurst(0, 0, 0, 1).ringCount == 1);
    LCHECK(smashAttackBurst(0, 0, 0, 4).pillarCount == 2 && smashAttackBurst(0, 0, 0, 4).ringCount == 3);
    // First loop: Gaussian / 2 scatter in x and z around the centre, y the centre itself, speeds each Gaussian * 0.2.
    const MeleeParticleSpawn pillar = smashAttackPillar(burst, 2.0, -4.0, 1.0, -2.0, 0.5);
    LCHECK(near(pillar.x, 11.5) && near(pillar.z, -5.5) && near(pillar.y, 64.0));
    LCHECK(near(pillar.vx, 0.2 * 1.0, 1.0e-7) && near(pillar.vy, 0.2 * -2.0, 1.0e-7) && near(pillar.vz, 0.2 * 0.5, 1.0e-7));
    // Second loop: 3.5 cos(i) and 3.5 sin(i) added to the centre, scatter as before, speeds each Gaussian * 0.05.
    const MeleeParticleSpawn ring0 = smashAttackRing(burst, 0, 0.0, 0.0, 2.0, 4.0, -6.0);
    LCHECK(near(ring0.x, 10.5 + 3.5) && near(ring0.z, -3.5) && near(ring0.y, 64.0));
    LCHECK(near(ring0.vx, 0.05 * 2.0, 1.0e-7) && near(ring0.vy, 0.05 * 4.0, 1.0e-7) && near(ring0.vz, 0.05 * -6.0, 1.0e-7));
    const MeleeParticleSpawn ring1 = smashAttackRing(burst, 1, 1.0, 2.0, 0.0, 0.0, 0.0);
    LCHECK(near(ring1.x, 10.5 + 3.5 * std::cos(1.0) + 0.5) && near(ring1.z, -3.5 + 3.5 * std::sin(1.0) + 1.0));

    // dust_pillar: the block's picture dimmed to 0.6 * tint, speed (gx / 30, ySpeed + gy / 2, gz / 30), lifetime 20 + nextInt(20), gravity 1,
    // colliding, a quarter of the picture cut at texU/texV in [0, 3), and it asks the spawn policy like any non-forced particle.
    {
        ParticleSystem engine;
        engine.spawnDustPillar(1.5, 2.0, 3.5, 0.125, 3.0, -2.0, 6.0, 4, 0x804020);
        LCHECK(engine.count() == 1);
        const Particle& p = engine.particles().front();
        LCHECK(p.x == 1.5 && p.y == 2.0 && p.z == 3.5);
        LCHECK(near(p.vx, 3.0 / 30.0) && near(p.vy, 0.125 - 1.0) && near(p.vz, 6.0 / 30.0));
        LCHECK(p.lifetime >= 20.0 && p.lifetime <= 39.0 && p.lifetime == static_cast<int>(p.lifetime));
        LCHECK(p.size >= 0.05f && p.size <= 0.1f && p.layer == 4);
        LCHECK(p.gameGravity == 1.0f && p.collide);
        LCHECK(near(p.color[0], 0.6 * (0x80 / 255.0), 1.0e-6) && near(p.color[1], 0.6 * (0x40 / 255.0), 1.0e-6) &&
               near(p.color[2], 0.6 * (0x20 / 255.0), 1.0e-6));
        LCHECK(p.texU >= 0.0f && p.texU < 3.0f && p.texV >= 0.0f && p.texV < 3.0f);
        engine.setSpawnPolicy([](double, double, double) { return false; });
        engine.spawnDustPillar(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 4, 0xFFFFFF);
        LCHECK(engine.count() == 1);
    }
}

void testParticleEmitters() {
    using namespace falcon;

    // The list: ids that are never 0, and update, move, remove and find.
    {
        ParticleEmitters emitters;
        EmitterSpec spec;
        spec.layer = 0;
        spec.rate = 1.0f;
        const std::uint32_t first = emitters.add(spec);
        const std::uint32_t second = emitters.add(spec);
        LCHECK(first != 0 && second != 0 && first != second);
        LCHECK(emitters.count() == 2 && emitters.find(first) != nullptr && emitters.find(second) != nullptr);
        spec.rate = 0.0f;
        LCHECK(emitters.update(first, spec));
        LCHECK(emitters.move(first, 5.0, 6.0, 7.0));
        LCHECK(emitters.find(first)->spec.x == 5.0 && emitters.find(first)->spec.rate == 0.0f);
        LCHECK(emitters.remove(second));
        LCHECK(emitters.count() == 1 && emitters.find(second) == nullptr);
        LCHECK(!emitters.remove(second));  // (gone is gone)
        LCHECK(!emitters.update(4242, spec) && !emitters.move(4242, 0.0, 0.0, 0.0));
    }

    // The rate over time: 2.5 a tick is 2, then 3, then 2, then 3 - ten particles in four ticks, not eight and not twelve.
    {
        ParticleSystem engine;
        ParticleEmitters emitters;
        EmitterSpec spec;
        spec.layer = 0;
        spec.rate = 2.5f;
        spec.duration = 0.0;  // (runs until it is removed)
        spec.gravity = 0.0f;
        spec.drag = 1.0f;
        spec.lifetimeMin = spec.lifetimeMax = 10.0f;
        const std::uint32_t id = emitters.add(spec);
        for (int i = 0; i < 4; ++i) emitters.tick(engine);
        LCHECK(engine.count() == 10);
        LCHECK(emitters.find(id)->emitted == 10 && emitters.find(id)->dropped == 0);
        LCHECK(emitters.dropped() == 0);
    }

    // The duration: an emitter of 0.2 s runs four ticks (the game's twenty a second) and is then gone from the list.
    {
        ParticleSystem engine;
        ParticleEmitters emitters;
        EmitterSpec spec;
        spec.layer = 0;
        spec.rate = 5.0f;
        spec.duration = 0.2;
        emitters.add(spec);
        for (int i = 0; i < 4; ++i) emitters.tick(engine);
        LCHECK(engine.count() == 20 && emitters.count() == 1);
        emitters.tick(engine);
        LCHECK(emitters.count() == 0);
        LCHECK(engine.count() == 20);  // (its particles are not taken with it)
    }

    // The shapes: where the particles of each one land, round the emitter at (10, 64, 10) with nothing else moving them.
    {
        const auto spreadOf = [](EmitterSpec spec) {
            ParticleSystem engine;
            ParticleEmitters emitters;
            spec.layer = 0;
            spec.rate = 200.0f;
            spec.duration = 0.0;
            spec.gravity = 0.0f;
            spec.drag = 1.0f;
            spec.spread = 0.0f;
            spec.x = 10.0;
            spec.y = 64.0;
            spec.z = 10.0;
            emitters.add(spec);
            emitters.tick(engine);
            return engine.particles();  // (a copy: the pool is not looked at again after this)
        };
        LCHECK(spreadOf([] { EmitterSpec s; s.shape = EmitterShape::Point; return s; }()).size() == 200);

        // A point: every one of them exactly on it.
        {
            EmitterSpec spec;
            spec.shape = EmitterShape::Point;
            bool exact = true;
            for (const Particle& p : spreadOf(spec)) {
                if (std::fabs(p.x - 10.0) > 1.0e-9 || std::fabs(p.y - 64.0) > 1.0e-9 || std::fabs(p.z - 10.0) > 1.0e-9) exact = false;
            }
            LCHECK(exact);
        }
        // A sphere: on its surface, two blocks out, all the way round (and not all on one side).
        {
            EmitterSpec spec;
            spec.shape = EmitterShape::Sphere;
            spec.radius = 2.0;
            bool shell = true, up = false, down = false;
            for (const Particle& p : spreadOf(spec)) {
                const double r = std::sqrt((p.x - 10.0) * (p.x - 10.0) + (p.y - 64.0) * (p.y - 64.0) + (p.z - 10.0) * (p.z - 10.0));
                if (std::fabs(r - 2.0) > 1.0e-6) shell = false;
                if (p.y > 65.5) up = true;
                if (p.y < 62.5) down = true;
            }
            LCHECK(shell && up && down);
        }
        // A box: on one of its six faces, inside the two other half extents.
        {
            EmitterSpec spec;
            spec.shape = EmitterShape::Box;
            spec.halfExtents = {1.0, 2.0, 0.5};
            bool face = true;
            for (const Particle& p : spreadOf(spec)) {
                const double dx = std::fabs(p.x - 10.0), dy = std::fabs(p.y - 64.0), dz = std::fabs(p.z - 10.0);
                if (dx > 1.0 + 1.0e-9 || dy > 2.0 + 1.0e-9 || dz > 0.5 + 1.0e-9) face = false;
                if (std::fabs(dx - 1.0) > 1.0e-9 && std::fabs(dy - 2.0) > 1.0e-9 && std::fabs(dz - 0.5) > 1.0e-9) face = false;
            }
            LCHECK(face);
        }
        // A line: along the axis, its two ends a `length` either side of the emitter, and no thickness at all.
        {
            EmitterSpec spec;
            spec.shape = EmitterShape::Line;
            spec.axis = {1.0, 0.0, 0.0};
            spec.length = 2.0;
            bool straight = true, both = false, other = false;
            for (const Particle& p : spreadOf(spec)) {
                if (std::fabs(p.y - 64.0) > 1.0e-9 || std::fabs(p.z - 10.0) > 1.0e-9) straight = false;
                if (std::fabs(p.x - 10.0) > 2.0 + 1.0e-9) straight = false;
                if (p.x > 11.5) both = true;
                if (p.x < 8.5) other = true;
            }
            LCHECK(straight && both && other);
        }
        // A ring: the circle of its radius round the axis, flat across it.
        {
            EmitterSpec spec;
            spec.shape = EmitterShape::Ring;
            spec.axis = {0.0, 1.0, 0.0};
            spec.radius = 1.5;
            bool round = true, quarter = false;
            for (const Particle& p : spreadOf(spec)) {
                if (std::fabs(p.y - 64.0) > 1.0e-9) round = false;
                const double r = std::sqrt((p.x - 10.0) * (p.x - 10.0) + (p.z - 10.0) * (p.z - 10.0));
                if (std::fabs(r - 1.5) > 1.0e-6) round = false;
                if (p.x > 10.0 && p.z > 10.0) quarter = true;
            }
            LCHECK(round && quarter);
        }
        // A cone: its apex at the emitter, its mouth `radius` wide at `length` away - so every particle is inside it, and they are not all on the axis.
        {
            EmitterSpec spec;
            spec.shape = EmitterShape::Cone;
            spec.axis = {0.0, 1.0, 0.0};
            spec.radius = 1.0;
            spec.length = 2.0;
            bool inside = true, wide = false;
            for (const Particle& p : spreadOf(spec)) {
                const double t = p.y - 64.0;
                if (t < -1.0e-9 || t > 2.0 + 1.0e-9) inside = false;
                const double r = std::sqrt((p.x - 10.0) * (p.x - 10.0) + (p.z - 10.0) * (p.z - 10.0));
                if (r > 1.0 * t / 2.0 + 1.0e-9) inside = false;
                if (r > 0.5) wide = true;
            }
            LCHECK(inside && wide);
        }
    }

    // The motions: away from the emitter, at it, up the axis, round it, or exactly the speed it was given whatever the shape put it.
    {
        const auto firstOf = [](EmitterSpec spec) {
            ParticleSystem engine;
            ParticleEmitters emitters;
            spec.layer = 0;
            spec.rate = 1.0f;
            spec.duration = 0.0;
            spec.spread = 0.0f;
            spec.speedMin = spec.speedMax = 0.1f;
            spec.gravity = 0.0f;
            spec.drag = 1.0f;
            spec.x = 10.0;
            spec.y = 64.0;
            spec.z = 10.0;
            emitters.add(spec);
            emitters.tick(engine);
            return engine.particles().front();
        };
        EmitterSpec spec;
        spec.shape = EmitterShape::Sphere;
        spec.radius = 2.0;
        spec.motion = EmitterMotion::Outward;
        Particle outward = firstOf(spec);
        LCHECK(outward.vx * (outward.x - 10.0) + outward.vy * (outward.y - 64.0) + outward.vz * (outward.z - 10.0) > 0.0);
        LCHECK(std::fabs(std::sqrt(outward.vx * outward.vx + outward.vy * outward.vy + outward.vz * outward.vz) - 0.1) < 1.0e-6);

        spec.motion = EmitterMotion::Inward;
        Particle inward = firstOf(spec);
        LCHECK(inward.vx * (inward.x - 10.0) + inward.vy * (inward.y - 64.0) + inward.vz * (inward.z - 10.0) < 0.0);

        spec.motion = EmitterMotion::Upward;
        Particle upward = firstOf(spec);
        LCHECK(upward.vy > 0.0 && upward.vx == 0.0 && upward.vz == 0.0);

        spec.shape = EmitterShape::Ring;
        spec.radius = 1.5;
        spec.axis = {0.0, 1.0, 0.0};
        spec.motion = EmitterMotion::Orbit;
        Particle orbit = firstOf(spec);
        const double radial = orbit.vx * (orbit.x - 10.0) + orbit.vz * (orbit.z - 10.0);  // (across the ring's plane, not into or out of it)
        LCHECK(std::fabs(radial) < 1.0e-6 && std::fabs(orbit.vy) < 1.0e-6);

        spec.motion = EmitterMotion::Fixed;
        spec.velocity = {0.02, 0.05, -0.01};
        Particle fixed = firstOf(spec);
        LCHECK(near(fixed.vx, 0.02) && near(fixed.vy, 0.05) && near(fixed.vz, -0.01));
    }

    // The anchor: an emitter that follows the player is where the anchor says (here 100 blocks away), at the offset it was given.
    {
        ParticleSystem engine;
        ParticleEmitters emitters;
        emitters.setAnchor([] { return std::array<double, 3>{100.0, 70.0, -50.0}; });
        EmitterSpec spec;
        spec.layer = 0;
        spec.rate = 5.0f;
        spec.anchor = EmitterAnchor::Player;
        spec.x = 1.0;  // (an offset from the anchor, not a place in the world)
        spec.y = 2.0;
        spec.z = 3.0;
        spec.shape = EmitterShape::Point;
        spec.spread = 0.0f;
        emitters.add(spec);
        emitters.tick(engine);
        bool placed = true;
        for (const Particle& p : engine.particles()) {
            if (std::fabs(p.x - 101.0) > 1.0e-9 || std::fabs(p.y - 72.0) > 1.0e-9 || std::fabs(p.z + 47.0) > 1.0e-9) placed = false;
        }
        LCHECK(engine.count() == 5 && placed);
    }

    // The colour ramp: the tint of the particles goes from the one the emitter started with to the one it ends with, over its life.
    {
        ParticleSystem engine;
        ParticleEmitters emitters;
        EmitterSpec spec;
        spec.layer = 0;
        spec.rate = 1.0f;
        spec.duration = 1.0;  // (twenty ticks: the last one is the far end of the ramp)
        spec.colour = {1.0f, 0.0f, 0.0f};
        spec.colourEnd = {0.0f, 0.0f, 1.0f};
        emitters.add(spec);
        emitters.tick(engine);
        const std::array<float, 3> first = engine.particles().front().color;
        LCHECK(first[0] > 0.9f && first[2] < 0.1f);
        for (int i = 0; i < 19; ++i) emitters.tick(engine);
        const std::array<float, 3> last = engine.particles().back().color;
        LCHECK(last[2] > 0.99f && last[0] < 0.01f);
    }

    // The cap: an emitter that puts out more than the pool has room for is refused by it, particle by particle, and says so in its own counter - so the mod
    // behind it can turn itself down instead of quietly stealing every other particle in the world.
    {
        ParticleSystem engine;
        Particle p = makeParticle(0.0, 0.0, 0.0);
        p.lifetime = 1000.0;
        p.gravity = 0.0f;
        for (std::size_t i = 0; i < ParticleSystem::kMaxParticles; ++i) engine.add(p);
        LCHECK(engine.count() == ParticleSystem::kMaxParticles && engine.dropped() == 0);
        ParticleEmitters emitters;
        EmitterSpec spec;
        spec.layer = 0;
        spec.rate = 50.0f;
        spec.duration = 0.0;
        const std::uint32_t id = emitters.add(spec);
        emitters.tick(engine);
        LCHECK(engine.count() == ParticleSystem::kMaxParticles);  // (the cap holds)
        LCHECK(emitters.find(id)->emitted == 50);
        LCHECK(emitters.find(id)->dropped == 50);                 // (every one of them was thrown away)
        LCHECK(emitters.dropped() == 50);
        LCHECK(engine.dropped() == 50);
    }

    // An emitter whose name this game's assets do not have puts nothing out, and puts it out quietly: no particles, no counter moved, still listed.
    {
        ParticleSystem engine;
        ParticleEmitters emitters;
        EmitterSpec spec;
        spec.name = "no_such_particle";
        spec.rate = 10.0f;
        spec.duration = 0.0;
        const std::uint32_t id = emitters.add(spec);
        for (int i = 0; i < 3; ++i) emitters.tick(engine);
        LCHECK(engine.count() == 0);
        LCHECK(emitters.find(id) != nullptr && emitters.find(id)->emitted == 0 && emitters.find(id)->dropped == 0);
    }

    // The whole loop: an emitter of a hundred a tick in a real pool, ticked twenty times - and the sequence a burst at one place leaves behind is still the old one.
    {
        ParticleSystem engine;
        ParticleEmitters emitters;
        EmitterSpec spec;
        spec.layer = 0;
        spec.rate = 100.0f;
        spec.duration = 0.0;
        spec.lifetimeMin = spec.lifetimeMax = 1.0f;
        spec.speedMin = spec.speedMax = 0.05f;
        spec.shape = EmitterShape::Sphere;
        spec.radius = 0.5;
        const std::uint32_t id = emitters.add(spec);
        for (int i = 0; i < 20; ++i) {
            emitters.tick(engine);
            engine.tick(nullptr);
        }
        LCHECK(engine.count() > 0 && engine.count() <= ParticleSystem::kMaxParticles);
        LCHECK(emitters.find(id)->emitted == 2000);
        LCHECK(engine.dropped() == 0);
    }
}
