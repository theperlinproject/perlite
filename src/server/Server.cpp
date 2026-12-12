#include "world/container/ContainerKind.hpp"
#include "server/Server.hpp"
#include "server/EmbeddedPause.hpp"
#include "server/JoinTerrain.hpp"
#include "network/session/GameplayRules.hpp"
#include "world/actor/projectile/WeatherRules.hpp"
#include "world/level/end/DragonFight.hpp"
#include "world/level/structure/Templates.hpp"
#include "common/ParallelFor.hpp"
#include "world/level/block/Waterlog.hpp"
#include "world/level/block/PistonArm.hpp"
#include "world/actor/mob/MobRegistry.hpp"
#include "world/actor/mob/VanillaEntities.hpp"
#include "world/level/block/VoxelShapes.hpp"
#include "server/vanilla/BedrockData.hpp"
#include "server/vanilla/CreativeCatalog.hpp"
#include "server/vanilla/CreativeCatalogData.hpp"
#include "world/crafting/Recipes.hpp"

#include "network/auth/LoginVerifier.hpp"
#include "common/Json.hpp"
#include "common/Log.hpp"
#include "world/level/block/BlockCatalog.hpp"
#include "world/level/block/Blocks.hpp"
#include "world/actor/ActorManager.hpp"
#include "world/loot/Loot.hpp"
#include "world/loot/BedrockLoot.hpp"
#include "world/level/levelgen/vanilla/VanillaDimension.hpp"
#include "world/level/levelgen/bedrock/BlockTraits.hpp"

#include "protocol/Packets.hpp"
#include "common/Strings.hpp"
#include "common/JsonText.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace perlite {
    namespace {

        std::string FullBlockName(const std::string& n) {
            return !n.contains(':') ? "minecraft:" + n : n;
        }
    }

    Server::Server(ServerConfig cfg) : config(std::move(cfg)) {
        spawnY = FlatSurfaceY(config);
        InitGameRules();
        tickRateTarget = std::max<uint32_t>(1, config.tickRate);
        loopback = std::make_unique<LoopbackListener>();
        plugins = std::make_unique<PluginHost>(*this);
        for (int d = 0; d < kDimensionCount; d++)
            mobWorlds[static_cast<size_t>(d)] = std::make_unique<ActorManager>(*this, d);
        mobWorld = mobWorlds[0].get();
        fight = std::make_unique<DragonFight>(*this);
        fight->Load("");
    }

    Server::~Server() {
        Stop();
        Recipes::Instance().ClearPluginRecipes(this);
    }

    bool Server::Start(std::string& error) {
        if (started)
            return true;
        if (config.generator == "vanilla")
            config.generator = "bedrock"; // legacy embedded hosts and configuration
        if (config.generator != "flat" && config.generator != "bedrock") {
            error = "unknown generator '" + config.generator + "' (\"flat\" or \"bedrock\")";
            return false;
        }

        const auto startClock = std::chrono::steady_clock::now();
        {
            static const char* modes[] = {"SURVIVAL", "CREATIVE", "ADVENTURE", "SPECTATOR"};
            LogInfo(std::string("Default game type: ") + modes[std::clamp(config.gameMode, 0, 3)]);
        }
        if (config.randomSeed) {
            std::random_device device;
            config.seed = (static_cast<uint64_t>(device()) << 32) ^ device();
            config.randomSeed = false;
            LogInfo("No level-seed set, using random seed " + std::to_string(static_cast<int64_t>(config.seed)));
        }
        LogInfo("Preparing level \"" + config.levelName + "\"");
        if (!OpenWorld(error))
            return false;
        if (config.compressionAlgorithm == "snappy") {
            LogWarn("compression-algorithm=snappy is not built; using zlib");
            config.compressionAlgorithm = "zlib";
        }
        if (config.udpPublicBegin != 0 || !config.udpPublicAddress.empty())
            LogWarn("server-udp-ports: the public side of the mapping is not announced to clients (webrtc "
                    "picks the candidate address); forward the same port numbers");
        if (!config.blockNetworkIdsAreHashes) {
            LogWarn("block-network-ids-are-hashes=false is not supported; block ids stay hashes");
            config.blockNetworkIdsAreHashes = true;
        }
        {
            // The embedding host runs one world at a time. Registrations from its previous
            // server instance must not survive disabling or removing a mod.
            MobRegistry::Instance().ClearContent();
            LootTables::Instance().ResetOverrides();
            BlockCatalog& catalog = BlockCatalog::Instance();
            catalog.ClearContentAliases();
            std::string catalogError;
            const std::string states = BlockCatalog::FindFile(config.blockDataDir, "block_states.json");
            const std::string names = BlockCatalog::FindFile(config.blockDataDir, "block_destroy.tsv");
            const std::string extra = BlockCatalog::FindFile(config.blockDataDir, "extra_items.txt");
            if (states.empty() || !catalog.Load(states, names, catalogError, extra)) {
                catalog.LoadBuiltin();
                LogWarn(
                    "block data not found" +
                    (catalogError.empty() ? std::string() : " (" + catalogError + ")") +
                    ": using the built-in list of " + std::to_string(catalog.Items().size()) +
                    " blocks; set block_data_dir to a folder with block_states.json and block_destroy.tsv");
            } else {
                LogInfo("Block data: " + std::to_string(catalog.StateCount()) + " states, " +
                        std::to_string(catalog.Items().size()) + " items");
            }
            {
                BedrockData& vanilla = BedrockData::Instance();
                const std::filesystem::path dir = BedrockData::Find(config.blockDataDir);
                std::string vanillaError;
                bool vanillaLoaded = !dir.empty() && vanilla.Load(dir, vanillaError);
                if (!vanillaLoaded) {
                    if (!dir.empty())
                        LogWarn("Vanilla item data in " + dir.string() + " is unusable (" + vanillaError +
                                "): using the built-in copy");
                    vanillaError.clear();
                    vanillaLoaded = vanilla.LoadBuiltin(vanillaError);
                }
                if (vanillaLoaded) {
                    std::vector<CatalogItem> items;
                    items.reserve(vanilla.Items().size());
                    for (const VanillaItem& v : vanilla.Items()) {
                        CatalogItem item;
                        item.name = v.name;
                        item.networkId = v.networkId;
                        item.version = v.version;
                        item.componentBased = v.componentBased;
                        item.maxStack = v.maxStack;
                        item.maxDurability = v.maxDurability;
                        items.push_back(std::move(item));
                    }
                    catalog.UseVanillaItems(items);
                    LogInfo("Vanilla data: " + std::to_string(catalog.Items().size()) + " items, " +
                            std::to_string(vanilla.BlockProperties().size()) + " data-driven blocks");
                } else {
                    LogWarn("Vanilla item data not found" +
                            (vanillaError.empty() ? std::string() : " (" + vanillaError + ")") +
                            ": Bedrock clients will not be able to join; set PERLITE_BEDROCK_DATA to the "
                            "data/bedrock folder");
                }
            }
            // Shields carry an extra field in every item stack, so the id must be known before any item
            // packet (creative list, recipes) is encoded; clients that know it read that field.
            if (const CatalogItem* shield = catalog.ItemByName("minecraft:shield"))
                net::context::SetShieldItemID(shield->networkId);
            BuildItemPackets();
            // Native gameplay catalogs are authoritative. Never discover or import a BDS pack.
            config.resolvedVanillaPack.clear();
            config.structurePack.clear();
            config.vanillaPackResolved = true;
            config.downloadVanillaPack = config.downloadStructures = false;
            Recipes::Instance().SetPackDir({});
            bedrockloot::Load({});
            VanillaEntities::Instance().LoadBuiltin();
            MobRegistry::Instance().ApplyVanilla(VanillaEntities::Instance());
            VoxelShapes::Instance().LoadBuiltin();
            LogInfo("Using built-in gameplay, spawning, terrain and crafting rules (no BDS assets)");
            Recipes::Instance().Load();
        }
        BackendChoice choice = CreateTerrainBackend(config);
        if (!choice.backend) {
            error = "no terrain backend: " + choice.note;
            return false;
        }
        LogInfo("Terrain generator: " + std::string(choice.backend->Name()) +
                (choice.note.empty() ? "" : " (" + choice.note + ")"));
        {
            int x = 0, y = FlatSurfaceY(config), z = 0;
            const auto spawnStart = std::chrono::steady_clock::now();
            if (levelLoaded) {
                x = spawnX;
                y = spawnY;
                z = spawnZ;
            } else if (config.generator != "flat" && choice.backend->FindSpawn(x, y, z))
                LogInfo("World spawn at " + std::to_string(x) + ", " + std::to_string(y) + ", " +
                        std::to_string(z) + " (" +
                        std::to_string(static_cast<int>(std::chrono::duration<double, std::milli>(
                                                            std::chrono::steady_clock::now() - spawnStart)
                                                            .count())) +
                        " ms)");
            spawnX = x;
            spawnY = y;
            spawnZ = z;
        }
        chunks = std::make_unique<ChunkManager>(std::move(choice.backend), config.maxThreads);
        chunks->SetStore(storage.get());
        if (storage && !levelLoaded)
            storage->SaveLevel(CurrentLevelInfo());
        bonusPending = !levelLoaded && config.bonusChest;
        spawnSettlePending = !levelLoaded;

        RegisterBuiltins();

        std::string listenError;
        if (!loopback->Start(events, listenError)) {
            error = "loopback: " + listenError;
            return false;
        }
        if (config.xboxAuth && !config.loopbackOnly)
            auth::StartTokenKeyRefresh();
        const bool wantNetherNet = config.nethernet && !config.loopbackOnly;
        if (wantNetherNet) {
            nethernet = CreateNetherNetListener(config, [this] {
                std::ostringstream o;
                o << "{\"name\":\"" << ::perlite::json::Escape(config.name)
                  << "\",\"protocol\":2225,\"version\":\"1.26.60\",\"level\":\""
                  << ::perlite::json::Escape(config.levelName) << "\",\"players\":" << onlineCount.load()
                  << ",\"maxPlayers\":" << config.maxPlayers << ",\"gameType\":" << config.gameMode << "}";
                return o.str();
            });
            if (!nethernet) {
                error = "this build has no NetherNet support (rebuild with PERLITE_NETHERNET=ON), or "
                        "set loopback_only";
                return false;
            }
            if (!nethernet->Start(events, error))
                return false;
            LogInfo("Starting Minecraft server on " +
                    (config.bindAddress == "0.0.0.0" || config.bindAddress.empty() ? std::string("*")
                                                                                    : config.bindAddress) +
                    ":" + std::to_string(config.port) + " (TCP join requests, UDP gameplay)");
        }
        {
            const bool persist = !config.loopbackOnly;
            allowList.Load(persist ? AllowlistPath() : std::string());
            banList.Load(persist ? config.dataDir + "/banned-players.json" : std::string());
            ipBans.Load(persist ? config.dataDir + "/banned-ips.json" : std::string());
            const std::string permissionsPath = PermissionsPath();
            const bool fresh = persist && !std::filesystem::exists(permissionsPath);
            permissionList.Load(persist ? permissionsPath : std::string());
            if (fresh) {
                AccessList legacyOps;
                legacyOps.Load(config.dataDir + "/ops.json");
                for (const AccessEntry& e : legacyOps.Entries())
                    permissionList.SetPermission(e.name, e.xuid, "operator");
                if (!legacyOps.Entries().empty())
                    LogInfo("Imported " + std::to_string(legacyOps.Entries().size()) +
                            " operators from ops.json into permissions.json");
            }
            for (const std::string& o : config.operators)
                permissionList.SetPermission(o, std::string(), "operator");
            if (persist) {
                permissionList.Save();
                allowList.Save();
            }
            if (config.whitelist && !config.loopbackOnly)
                LogInfo("Allow-list is on: " + std::to_string(allowList.Entries().size()) + " entries in " +
                        allowList.Path());
        }
        packs.Load(config.loopbackOnly ? std::string() : config.dataDir, config.texturepackRequired);
        if (config.loopbackOnly && config.hostPluginsProvided) {
            // A separate server instance and data directory for each local save.
            std::string folder = !config.worldFolder.empty() ? config.worldFolder : config.levelName;
            for (char& c : folder) if (std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos) c = '_';
            if (folder.empty() || folder == "." || folder == "..") folder = "world";
            const std::string worldDirectory = storage ? storage->Directory() :
                (std::filesystem::path(config.dataDir) / "worlds" / folder).string();
            plugins->LoadEmbedded(config.hostPlugins, worldDirectory);
        } else plugins->LoadDirectory(config.pluginDir);
        if(storage)for(int d=0;d<kDimensionCount;++d) {
            nbt::Value data;
            if(!storage->LoadActors(d,data)||!MobsIn(d).LoadPersistent(data)) {
                error="invalid or unsupported saved Perlite actors in dimension "+std::to_string(d)+"; restore a backup or enable its required mods";
                plugins->UnloadAll();
#if PERLIN_API_REVISION >= 9
        pluginAsync.Clear();
#endif
                Recipes::Instance().ClearPluginRecipes(this);
#if PERLIN_API_REVISION >= 8
                pluginRecipes.clear();
#endif
                if (nethernet) nethernet->Stop();
                loopback->Stop();
                return false;
            }
        }

        started = true;
        PrepareSpawnArea();
        LogInfo("Done (" + [&] {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%.3f",
                          std::chrono::duration<double>(std::chrono::steady_clock::now() - startClock).count());
            return std::string(buf);
        }() + "s)! For help, type \"help\"");

        return true;
    }

    void Server::NoteLag(std::chrono::milliseconds behind) {
        static std::chrono::steady_clock::time_point lastWarned;
        const auto now = std::chrono::steady_clock::now();
        if (behind < std::chrono::milliseconds(2000) || now - lastWarned < std::chrono::seconds(15))
            return;
        lastWarned = now;
        const auto tickMs = std::chrono::duration_cast<std::chrono::milliseconds>(TickDelay()).count();
        LogWarn("Can't keep up! Is the server overloaded? Running " + std::to_string(behind.count()) + "ms or " +
                std::to_string(behind.count() / std::max<int64_t>(1, tickMs)) + " ticks behind");
    }

    void Server::PrepareSpawnArea() {
        constexpr int kRadius = 4; // 9 x 9 chunks, the area kept loaded around spawn
        constexpr auto kLimit = std::chrono::seconds(60);
        if (config.loopbackOnly) {
            if (spawnSettlePending)
                PreloadJoinTerrain(World(kOverworld), spawnX, spawnZ);
            return;
        }
        LogInfo("Preparing start region for dimension minecraft:overworld");
        ChunkManager& world = World(kOverworld);
        const ChunkPos centre{spawnX >> 4, spawnZ >> 4};
        std::vector<ChunkPos> area;
        for (int dx = -kRadius; dx <= kRadius; dx++)
            for (int dz = -kRadius; dz <= kRadius; dz++)
                area.push_back({centre.x + dx, centre.z + dz});
        const auto begin = std::chrono::steady_clock::now();
        auto lastReport = begin;
        int lastPercent = -1;
        while (true) {
            size_t ready = 0;
            for (const ChunkPos& pos : area)
                ready += world.Get(pos) ? 1 : 0;
            const int percent = static_cast<int>(ready * 100 / area.size());
            const auto now = std::chrono::steady_clock::now();
            if (percent != lastPercent && (now - lastReport >= std::chrono::seconds(1) || ready == area.size())) {
                LogInfo("Preparing spawn area: " + std::to_string(percent) + "%");
                lastReport = now;
                lastPercent = percent;
            }
            if (ready == area.size())
                break;
            if (now - begin > kLimit) {
                LogWarn("Spawn area is still generating after " + std::to_string(kLimit.count()) +
                        "s; finishing it in the background");
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            world.Pump();
        }
        LogInfo("Time elapsed: " +
                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - begin)
                                   .count()) +
                " ms");
    }

    void Server::Stop() {
        if (!started)
            return;
        started = false;
        LogInfo("Stopping server");
        locateCancel = true;
        for (std::thread& t : locateThreads)
            if (t.joinable())
                t.join();
        locateThreads.clear();
        // Do not lose generated structure loot when saving directly from the
        // pause menu after expanding render distance. Finalize only terrain
        // already integrated into memory, without advancing game time.
        if (embeddedPaused && chunks && storage)
            InitializeReadyChunks();
        CloseWorld();
        for (auto& [id, session] : sessions)
            session->Kick("Server closed");
        sessions.clear();
        if (nethernet)
            nethernet->Stop();
        loopback->Stop();
        plugins->UnloadAll();
#if PERLIN_API_REVISION >= 9
        pluginAsync.Clear();
#endif
        Recipes::Instance().ClearPluginRecipes(this);
#if PERLIN_API_REVISION >= 8
        pluginRecipes.clear();
#endif
        redstone.Clear();
        chunks.reset();
        for (auto& w : otherWorlds)
            w.reset();
    }

    void Server::Run() {
        using clock = std::chrono::steady_clock;
        auto next = clock::now();
        while (!stopRequested) {
            Tick();
            next += TickDelay();
            const auto now = clock::now();
            if (next < now) {
                NoteLag(std::chrono::duration_cast<std::chrono::milliseconds>(now - next));
                next = now;
            } else {
                std::this_thread::sleep_until(next);
            }
        }
    }

    bool Server::SetEmbeddedPaused(bool paused) {
        return QueueEmbeddedPause(events, config.loopbackOnly, paused);
    }

    std::chrono::nanoseconds Server::TickDelay() const {
        // Do not busy-spin if the host pauses during a /tick sprint or step.
        if (embeddedPaused)
            return std::chrono::milliseconds(50);
        if (sprintRemaining > 0 || (frozen && stepRemaining > 0))
            return std::chrono::nanoseconds(0);
        return std::chrono::nanoseconds(static_cast<int64_t>(1'000'000'000.0 / tickRateTarget));
    }

    double Server::TicksPerSecond() const {
        if (tickTimes.size() < 2)
            return 20.0;
        const double span = std::chrono::duration<double>(tickTimes.back() - tickTimes.front()).count();
        return span <= 0.0 ? 20.0 : std::min(20.0, static_cast<double>(tickTimes.size() - 1) / span);
    }

    namespace {
        // With PERLITE_TICK_PROFILE set, a tick slower than 50 ms is logged with the time of each part.
        // Times the parts of a tick. A tick that runs long is reported with its parts, so a "can't
        // keep up" has a cause in the log: always past 250 ms (at most every 10 s), and past 50 ms
        // with PERLITE_TICK_PROFILE set.
        class TickSections {
        public:
            TickSections() : last(std::chrono::steady_clock::now()), first(last) { parts.reserve(16); }
            void Mark(const char* name) {
                const auto now = std::chrono::steady_clock::now();
                parts.emplace_back(name, std::chrono::duration<double, std::milli>(now - last).count());
                last = now;
            }
            void Report(uint64_t tick) const {
                const double total =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - first).count();
                static const bool profiling = std::getenv("PERLITE_TICK_PROFILE") != nullptr;
                if (total < (profiling ? 50.0 : 250.0))
                    return;
                static std::chrono::steady_clock::time_point lastReport{};
                const auto now = std::chrono::steady_clock::now();
                if (!profiling && now - lastReport < std::chrono::seconds(10))
                    return;
                lastReport = now;
                std::string line = "Slow tick " + std::to_string(tick) + " (" + std::to_string(static_cast<int>(total)) +
                                   " ms):";
                for (const auto& [name, ms] : parts)
                    if (ms >= 1.0)
                        line += std::string(" ") + name + " " + std::to_string(static_cast<int>(ms)) + " ms";
                LogWarn(line);
            }

        private:
            std::chrono::steady_clock::time_point last, first;
            std::vector<std::pair<const char*, double>> parts;
        };
    }

    void Server::InitializeReadyChunks() {
        // Animals come with new land only: a chunk read back from the world does not breed a new herd.
        const auto fresh = [](ChunkManager& w, ChunkPos pos) {
            const auto entry = w.Peek(pos);
            return entry && entry->column.generatedNow;
        };
        for (const ChunkPos& ready : chunks->TakeReady()) {
            const bool generated = fresh(*chunks, ready);
            LoadContainers(kOverworld, ready);
            ConsumeGenerated(kOverworld, ready);
            ConnectChunk(kOverworld, ready);
            QueueChunkRedstone(kOverworld, ready);
            if (generated)
                mobWorld->OnChunkReady(ready.x, ready.z);
        }
        for (size_t d = 0; d < otherWorlds.size(); d++)
            if (otherWorlds[d])
                for (const ChunkPos& ready : otherWorlds[d]->TakeReady()) {
                    const bool generated = fresh(*otherWorlds[d], ready);
                    LoadContainers(static_cast<int>(d), ready);
                    ConsumeGenerated(static_cast<int>(d), ready);
                    ConnectChunk(static_cast<int>(d), ready);
                    QueueChunkRedstone(static_cast<int>(d), ready);
                    if (generated)
                        MobsIn(static_cast<int>(d)).OnChunkReady(ready.x, ready.z);
                    if (static_cast<int>(d) == kEnd)
                        fight->OnChunkReady(ready.x, ready.z);
                }
    }

    void Server::Tick() {
        const auto began = std::chrono::steady_clock::now();
        tickTimes.push_back(began);
        while (tickTimes.size() > 101)
            tickTimes.pop_front();
        TickSections sections;
        chunks->Pump();
        sections.Mark("chunk pump");
        for (auto& w : otherWorlds)
            if (w)
                w->Pump();
        Pump();
        UpdateChunkViewers();
        sections.Mark("network");
        DrainLocate();
        const bool advance = AdvanceWorldTick(embeddedPaused, frozen, stepRemaining, sprintRemaining);
        if (advance) {
            tick++;
            if (RuleValue("dodaylightcycle"))
                dayTime++;
            TickWeather();
            TickSleep();
            if (frozen && stepRemaining > 0)
                stepRemaining--;
            TickItems();
            sections.Mark("items");
            InitializeReadyChunks();
            sections.Mark("chunks ready");
            mobWorld->Tick();
            for (int d = 1; d < kDimensionCount; d++)
                if (LoadedWorld(d) && (!PlayersIn(d).empty() || MobsIn(d).Count() > 0))
                    MobsIn(d).Tick();
            fight->Tick();
            TickContentSpawns();
            sections.Mark("mobs");
            TickContainers();
            TickAutomation();
            sections.Mark("containers");
            TickPortals();
            sections.Mark("portals");
            TickGravity();
            TickSupport();
            {
                const auto access=RedstoneWorld();
                // Pressure plates query the simulation's feet/ground-contact boxes.
                const auto touch=[&](int dim,double x,double y,double z,double width,bool living) {
                    const int by=static_cast<int>(std::floor(y+0.02));
                    if(y-by>0.30) return;
                    const double r=std::clamp(width*0.5,0.0,2.0);
                    for(int bx=static_cast<int>(std::floor(x-r));bx<=static_cast<int>(std::floor(x+r));++bx)
                        for(int bz=static_cast<int>(std::floor(z-r));bz<=static_cast<int>(std::floor(z+r));++bz)
                            if(x+r>bx+0.0625 && x-r<bx+0.9375 && z+r>bz+0.0625 && z-r<bz+0.9375)
                                redstone.PlateContact({dim,bx,by,bz},living,access);
                };
                if(redstone.HasPlates()) {
                for(Session* p:InGamePlayers()) if(!p->Dead()&&!p->Spectator())
                    touch(p->DimensionId(),p->X(),p->Y()-1.62,p->Z(),0.6,true);
                for(int dim=0;dim<kDimensionCount;++dim) if(LoadedWorld(dim))
                    for(const auto& m:MobsIn(dim).All()) if(!m.deathTime&&m.health>0&&!m.projectile&&m.def)
                        touch(dim,m.x,m.y,m.z,MobRegistry::Instance().BodyOf(m).width,true);
                for(const auto& item:itemEntities) if(!item.stack.Empty())
                    touch(item.dimension,item.x,item.y,item.z,0.25,false);
                }
                redstone.Tick(TickCount(),access);
            }
            TickFire();
            sections.Mark("blocks");
            TickFluids();
            sections.Mark("fluids");
            TickRandom();
            sections.Mark("random ticks");
            plugins->Pump();
            sections.Mark("plugins");
            AutosaveTick();
            sections.Mark("autosave");
            if (plugins->AnyoneListens(abi::Event::Tick))
                plugins->Dispatch<abi::Event::Tick>({.dt = 0.05f, .tick = tick});
        }
        sections.Mark("plugins+autosave");
        std::vector<Session*> players = InGamePlayers();
        onlineCount = static_cast<int>(players.size());
        for (Session* s : players)
            if (s->TakeMoved())
                for (Session* other : players)
                    if (other != s && other->DimensionId() == s->DimensionId())
                        other->SendMove(*s, 0);
        sections.Mark("movement");
        FlushBlockUpdates();
        sections.Mark("block updates");
        // Chunk sending gets a share of the tick; the session that goes first changes every tick so
        // none is always last when the time runs out.
        chunkSendDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
        {
            std::vector<Session*> order;
            order.reserve(sessions.size());
            for (auto& [id, session] : sessions)
                order.push_back(session.get());
            if (!order.empty()) {
                const size_t start = sessionRotation++ % order.size();
                for (size_t i = 0; i < order.size(); i++)
                    order[(start + i) % order.size()]->Tick(tick);
            }
        }
        sections.Mark("sessions");
        ReapClosed();
        // Fresh chunks streamed during pause have not had their gameplay
        // initialization (loot, mobs, redstone) processed yet. Do not evict
        // them before the first resumed tick consumes those pending records.
        if (!embeddedPaused && --unloadCountdown <= 0) {
            unloadCountdown = 100;
            UnloadFarChunks();
        }
        sections.Mark("unload");
        sections.Report(tick);
        if (advance) {
            tickMillis.push_back(
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
            if (tickMillis.size() > 100)
                tickMillis.pop_front();
            if (sprintRemaining > 0 && --sprintRemaining == 0) {
                const double seconds =
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - sprintStarted).count();
                char report[160];
                std::snprintf(report, sizeof report,
                              "Sprint completed with %.1f ticks per second, or %.2f ms per tick",
                              seconds > 0 ? static_cast<double>(sprintTotal) / seconds : 0.0,
                              sprintTotal > 0 ? seconds * 1000.0 / static_cast<double>(sprintTotal) : 0.0);
                Broadcast(report);
            }
        }
    }

    std::string Server::TickQuery() const {
        char line[200];
        std::string out = sprintRemaining > 0 ? "The game is sprinting"
                          : frozen            ? "The game is frozen"
                                              : "The game is running normally";
        std::snprintf(line, sizeof line, "\nTarget tick rate: %.1f per second.", tickRateTarget);
        out += line;
        if (!tickMillis.empty()) {
            std::vector<double> sorted(tickMillis.begin(), tickMillis.end());
            std::ranges::sort(sorted);
            double sum = 0;
            for (double v : sorted)
                sum += v;
            const auto pct = [&](double p) {
                return sorted[std::min(sorted.size() - 1,
                                       static_cast<size_t>(p * static_cast<double>(sorted.size())))];
            };
            std::snprintf(line, sizeof line, "\nAverage time per tick: %.1fms (Target: %.1fms)",
                          sum / static_cast<double>(sorted.size()), 1000.0 / tickRateTarget);
            out += line;
            std::snprintf(line, sizeof line,
                          "\nPercentiles: P50: %.1fms P95: %.1fms P99: %.1fms, sample: %zu", pct(0.5),
                          pct(0.95), pct(0.99), sorted.size());
            out += line;
        }
        return out;
    }

    void Server::RunTickCommand(Session* from, const std::string& args) {
        const auto reply = [&](const std::string& text) {
            if (from)
                from->SendRaw(text);
            else
                LogInfo(text);
        };
        std::istringstream in(args);
        std::string sub, arg;
        in >> sub >> arg;
        sub = str::Lower(sub);
        const auto parseTime = [](std::string text, int64_t& ticks) {
            if (text.empty())
                return false;
            double unit = 1;
            const char suffix = static_cast<char>(std::tolower(static_cast<unsigned char>(text.back())));
            if (suffix == 't' || suffix == 's' || suffix == 'd') {
                unit = suffix == 's' ? 20.0 : suffix == 'd' ? 24000.0 : 1.0;
                text.pop_back();
            }
            const auto v = str::ParseDouble(text);
            if (!v || *v < 1 || *v * unit > 10'000'000)
                return false;
            ticks = static_cast<int64_t>(*v * unit);
            return true;
        };
        if (sub == "query") {
            reply(TickQuery());
        } else if (sub == "rate") {
            if (const auto v = str::ParseDouble(arg); v && *v >= 1.0 && *v <= 10000.0) {
                tickRateTarget = *v;
                char text[96];
                std::snprintf(text, sizeof text, "Set the target tick rate to %.1f per second", *v);
                reply(text);
            } else {
                reply("§cUsage: /tick rate <1.0 - 10000.0>");
            }
        } else if (sub == "freeze") {
            frozen = true;
            reply("The game is frozen");
        } else if (sub == "unfreeze") {
            frozen = false;
            stepRemaining = 0;
            reply("The game is running normally");
        } else if (sub == "step") {
            if (arg == "stop") {
                if (stepRemaining > 0) {
                    stepRemaining = 0;
                    reply("Stopped tick stepping");
                } else {
                    reply("§cNo tick stepping in progress");
                }
                return;
            }
            int64_t n = 1;
            if (!arg.empty() && !parseTime(arg, n)) {
                reply("§cUsage: /tick step [time]");
                return;
            }
            if (!frozen) {
                reply("§cCannot step while the game is running; use /tick freeze first");
                return;
            }
            stepRemaining = n;
            reply("Stepping " + std::to_string(n) + " tick(s)");
        } else if (sub == "sprint") {
            if (arg == "stop") {
                if (sprintRemaining > 0) {
                    sprintRemaining = 0;
                    reply("Interrupted the current tick sprint");
                } else {
                    reply("§cNo tick sprint in progress");
                }
                return;
            }
            int64_t n = 0;
            if (!parseTime(arg, n)) {
                reply("§cUsage: /tick sprint <time|stop>");
                return;
            }
            sprintRemaining = sprintTotal = n;
            sprintStarted = std::chrono::steady_clock::now();
            reply("Sprinting " + std::to_string(n) + " tick(s)");
        } else {
            reply("§cUsage: /tick <query|rate|freeze|unfreeze|step|sprint>");
        }
    }

    void Server::SpawnItem(const ItemStack& stack, double x, double y, double z, double vx, double vy,
                           double vz, int pickupDelay, int dimension, bool fromFishing) {
        if (stack.Empty())
            return;
        ItemEntity item;
        item.id = nextEntityId++;
        item.stack = stack;
        item.stack.stackId = 0;
        item.x = x;
        item.y = y;
        item.z = z;
        item.vx = vx;
        item.vy = vy;
        item.vz = vz;
        item.pickupDelay = pickupDelay;
        item.fromFishing = fromFishing;
        item.dimension = dimension;
        itemEntities.push_back(item);
        for (Session* s : PlayersIn(dimension))
            s->ShowItem(itemEntities.back());
    }

    void Server::DropFromPlayer(Session& by, const ItemStack& original, bool checkHook) {
        ItemStack stack = original;
        if (stack.Empty()) return;
        if (checkHook && HookItemDrop(by, stack)) {
            const int remaining = by.Inventory().Give(stack);
            by.SendInventory();
            if (remaining == 0) return;
            // Forced overflow cannot be put back in a full inventory. Keep the
            // remainder as a world item rather than destroying it.
            stack.count = static_cast<uint16_t>(remaining);
        }
        // Thrown the way the player looks, up or down too, with a little scatter, from just below the eyes.
        static std::mt19937 rng{std::random_device{}()};
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        const double yaw = static_cast<double>(by.Yaw()) * 3.14159265358979323846 / 180.0;
        const double pitch = static_cast<double>(by.Pitch()) * 3.14159265358979323846 / 180.0;
        const double spin = unit(rng) * 2.0 * 3.14159265358979323846, spread = 0.02 * unit(rng);
        const double vx = -std::sin(yaw) * std::cos(pitch) * 0.3 + std::cos(spin) * spread;
        const double vy = -std::sin(pitch) * 0.3 + 0.1 + (unit(rng) - unit(rng)) * 0.1;
        const double vz = std::cos(yaw) * std::cos(pitch) * 0.3 + std::sin(spin) * spread;
        SpawnItem(stack, by.X(), by.Y() - 0.3, by.Z(), vx, vy, vz, 40, by.DimensionId());
    }

    void Server::TickItems() {
        if (itemEntities.empty())
            return;
        ChunkManager* world = chunks.get();
        int minY = kMinY;
        const auto solid = [&](double x, double y, double z) {
            const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)),
                      bz = static_cast<int>(std::floor(z));
            if (by < minY)
                return false;
            if (!world || !world->Peek({bx >> 4, bz >> 4}))
                return true;
            // Items fall through plants, flowers, water and the like, as they pass through players.
            return BlockSolid(world->GetBlock(bx, by, bz));
        };
        std::array<std::vector<Session*>, kDimensionCount> byDimension;
        for (int d = 0; d < kDimensionCount; d++)
            byDimension[static_cast<size_t>(d)] = PlayersIn(d);
        for (size_t i = 0; i < itemEntities.size();) {
            ItemEntity& it = itemEntities[i];
            world = LoadedWorld(it.dimension);
            minY = RangeOf(it.dimension).minY;
            const auto cx = static_cast<int>(std::floor(it.x)) >> 4;
            const auto cz = static_cast<int>(std::floor(it.z)) >> 4;
            if (!world || !world->Peek({cx, cz})) {
                ++i;
                continue;
            }
            const std::vector<Session*>& players = byDimension[static_cast<size_t>(std::clamp(it.dimension, 0, kDimensionCount - 1))];
            it.age++;
            const double ox = it.x, oy = it.y, oz = it.z;
            it.vy -= 0.04;
            double ny = it.y + it.vy;
            it.onGround = false;
            if (it.vy < 0) {
                const auto landing = gameplay::ItemLanding(it.y, ny, [&](int y) {
                    return solid(it.x, y, it.z);
                });
                if (landing) {
                    ny = *landing;
                    it.vy = 0;
                    it.onGround = true;
                }
            }
            it.y = ny;
            const double nx = it.x + it.vx, nz = it.z + it.vz;
            if (!solid(nx, it.y + 0.1, it.z))
                it.x = nx;
            else
                it.vx = 0;
            if (!solid(it.x, it.y + 0.1, nz))
                it.z = nz;
            else
                it.vz = 0;
            const double friction = it.onGround ? 0.6 * 0.98 : 0.98;
            it.vx *= friction;
            it.vz *= friction;
            it.vy *= 0.98;
            if (it.age >= 6000 || it.y < minY - 64) {
                for (Session* s : players)
                    s->HideItem(it.id);
                itemEntities.erase(itemEntities.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            // Items fly on the client from their motion: the position is corrected every few ticks
            // and when the item comes to rest.
            const bool movedNow = std::abs(it.x - ox) + std::abs(it.y - oy) + std::abs(it.z - oz) > 0.001;
            if (movedNow) {
                it.unsent = true;
                if ((it.age + static_cast<int>(it.id)) % 5 == 0) {
                    for (Session* s : players)
                        s->MoveItem(it);
                    it.unsent = false;
                }
            } else if (it.unsent) {
                for (Session* s : players)
                    s->MoveItem(it);
                it.unsent = false;
            }
            bool gone = false;
            if (it.age >= it.pickupDelay)
                for (Session* s : players) {
                    if (s->Spectator() || s->Dead())
                        continue;
                    const double dx = it.x - s->X(), dy = it.y - (s->Y() - 0.9), dz = it.z - s->Z();
                    if (dx * dx + dy * dy + dz * dz > 1.5 * 1.5)
                        continue;
                    if (HookItemPickup(*s, it.stack))
                        continue;
                    const int left = s->Inventory().Give(it.stack);
                    if (left == it.stack.count)
                        continue;
                    s->SendInventory();
                    if (left == 0) {
                        for (Session* o : players) {
                            o->TakeItem(it.id, s->Id());
                            o->HideItem(it.id);
                        }
                        gone = true;
                    } else {
                        // TakeItemActor removes the entire actor on the client. Refresh the
                        // actor instead when the player only had room for part of the stack.
                        it.stack.count = static_cast<uint16_t>(left);
                        for (Session* o : players) {
                            o->HideItem(it.id);
                            o->ShowItem(it);
                        }
                    }
                    break;
                }
            if (gone)
                itemEntities.erase(itemEntities.begin() + static_cast<std::ptrdiff_t>(i));
            else
                i++;
        }
    }

    void Server::Pump() {
        std::vector<NetEvent> batch;
        events.Drain(batch);
        for (NetEvent& e : batch) {
            switch (e.type) {
            case NetEvent::Type::Open: {
                const uint64_t id = nextRuntimeId++;
                sessions[id] = std::make_unique<Session>(*this, e.connection, id);
                e.connection->id = id;
                break;
            }
            case NetEvent::Type::Message:
                if (const auto it = sessions.find(e.connection->id); it != sessions.end())
                    it->second->OnMessage(e.data);
                break;
            case NetEvent::Type::Close:
                if (const auto it = sessions.find(e.connection->id); it != sessions.end())
                    it->second->Close();
                break;
            case NetEvent::Type::HostPause:
            case NetEvent::Type::HostResume: {
                const bool paused = e.type == NetEvent::Type::HostPause;
                if (!config.loopbackOnly || paused == embeddedPaused)
                    break;
                const auto now = std::chrono::steady_clock::now();
                if (paused)
                    embeddedPausedAt = now;
                else if (sprintRemaining > 0)
                    sprintStarted += now - embeddedPausedAt;
                embeddedPaused = paused;
                for (auto& [id, session] : sessions)
                    session->OnEmbeddedPause(paused);
                break;
            }
            }
        }
    }

    void Server::ReapClosed() {
        for (auto it = sessions.begin(); it != sessions.end();) {
            if (it->second->IsClosed())
                it = sessions.erase(it);
            else
                ++it;
        }
    }

    ActorManager* Server::ManagerOf(uint64_t entity) {
        for (auto& m : mobWorlds)
            if (m && m->Find(entity))
                return m.get();
        return nullptr;
    }

    std::vector<Session*> Server::PlayersIn(int dimension) {
        std::vector<Session*> out;
        for (auto& [id, s] : sessions)
            if (s->InGame() && s->DimensionId() == dimension)
                out.push_back(s.get());
        return out;
    }

    ChunkManager* Server::LoadedWorld(int dimension) const {
        if (dimension == kOverworld)
            return chunks.get();
        if (dimension < 0 || dimension >= kDimensionCount)
            return nullptr;
        return otherWorlds[static_cast<size_t>(dimension)].get();
    }

    ChunkManager& Server::World(int dimension) {
        if (dimension <= kOverworld || dimension >= kDimensionCount)
            return *chunks;
        auto& slot = otherWorlds[static_cast<size_t>(dimension)];
        if (!slot) {
            std::string error;
            const std::string label = dimension == kNether ? "nether" : "end";
            std::unique_ptr<TerrainBackend> backend = vanilla::VanillaDimensionBackend::Create(config, dimension, error);
            if (!backend) {
                LogError("Could not start the " + label + ": " + error);
                return *chunks;
            }
            LogInfo("Generating the " + label + " with " + backend->Name());
            slot = std::make_unique<ChunkManager>(std::move(backend), config.maxThreads, dimension);
            slot->SetStore(storage.get());
        }
        return *slot;
    }

    uint16_t Server::BlockAt(int dimension, int x, int y, int z) {
        ChunkManager& w = World(dimension);
        if (!w.Peek({x >> 4, z >> 4}))
            return BlockRegistry::kAir;
        return w.GetBlock(x, y, z);
    }

    void Server::UpdateChunkViewers() {
        for (int dim = kOverworld; dim < kDimensionCount; dim++) {
            ChunkManager* world = dim == kOverworld ? chunks.get() : otherWorlds[static_cast<size_t>(dim)].get();
            if (!world)
                continue;
            std::vector<ChunkManager::Viewer> viewers;
            for (auto& [id, s] : sessions)
                if (s->DimensionId() == dim && s->ChunkRadius() > 0)
                    viewers.push_back({{static_cast<int>(std::floor(s->X())) >> 4,
                                        static_cast<int>(std::floor(s->Z())) >> 4},
                                       s->ChunkRadius(), s->ChunkFlightLead()});
            world->SetViewers(std::move(viewers));
        }
    }

    void Server::UnloadFarChunks() {
        constexpr int kMargin = 4;
        for (int dim = kOverworld; dim < kDimensionCount; dim++) {
            ChunkManager* world = dim == kOverworld ? chunks.get() : otherWorlds[static_cast<size_t>(dim)].get();
            if (!world || world->Loaded() == 0)
                continue;
            std::vector<ChunkManager::Viewer> viewers;
            for (auto& [id, s] : sessions)
                if (s->DimensionId() == dim)
                    viewers.push_back({{static_cast<int>(std::floor(s->X())) >> 4, static_cast<int>(std::floor(s->Z())) >> 4},
                                       std::max(s->ChunkRadius(), 8)});
                else if (s->portalTicks > 0 && (dim == kNether || s->DimensionId() == kNether)) {
                    // Keep what a player standing in a nether portal is about to travel to.
                    const double scale = dim == kNether ? 1.0 / 8.0 : 8.0;
                    viewers.push_back({{static_cast<int>(std::floor(s->X() * scale)) >> 4,
                                        static_cast<int>(std::floor(s->Z() * scale)) >> 4},
                                       2});
                }
            if (dim == kEnd && !viewers.empty())
                for (const auto& [x, z, r] : fight->Anchors())
                    viewers.push_back({{x, z}, r});
            if (viewers.empty())
                continue;
            world->UnloadFar(viewers, kMargin);
        }
    }

    std::vector<Session*> Server::InGamePlayers() {
        std::vector<Session*> out;
        for (auto& [id, s] : sessions)
            if (s->InGame())
                out.push_back(s.get());
        return out;
    }

    Session* Server::FindSession(uint64_t id) {
        const auto it = sessions.find(id);
        return it == sessions.end() ? nullptr : it->second.get();
    }

    Session* Server::FindByName(const std::string& name) {
        const std::string wanted = str::Lower(name);
        for (auto& [id, s] : sessions)
            if (!s->Name().empty() && str::Lower(s->Name()) == wanted)
                return s.get();
        return nullptr;
    }

    std::string Server::AllowlistPath() const {
        const std::string legacy = config.dataDir + "/whitelist.json";
        std::error_code ec;
        return std::filesystem::exists(legacy, ec) ? legacy : config.dataDir + "/allowlist.json";
    }

    std::string Server::PermissionsPath() const {
        return config.dataDir + "/permissions.json";
    }

    std::string Server::PermissionOf(const std::string& name, const std::string& xuid) const {
        if (const AccessEntry* e = permissionList.Find(name, xuid))
            if (e->permission == "operator" || e->permission == "member" || e->permission == "visitor")
                return e->permission;
        return config.defaultPermission;
    }

    bool Server::IgnoresPlayerLimit(const std::string& name, const std::string& xuid) const {
        const AccessEntry* e = allowList.Find(name, xuid);
        return e && e->ignoresPlayerLimit;
    }

    bool Server::IsOperatorName(const std::string& name) const {
        return config.loopbackOnly || PermissionOf(name, std::string()) == "operator";
    }

    bool Server::IsOperator(const std::string& name, const std::string& xuid) const {
        return config.loopbackOnly || PermissionOf(name, xuid) == "operator";
    }

    std::string Server::SetOperator(const std::string& name, bool op) {
        Session* online = FindByName(name);
        const std::string shown = online ? online->Name() : name;
        const std::string xuid = online ? online->Xuid() : std::string();
        const bool already = PermissionOf(shown, xuid) == "operator";
        permissionList.SetPermission(shown, xuid, op ? "operator" : "member");
        if (online)
            online->SetOperator(op);
        if (op)
            return already ? shown + " is already an operator" : "Opped " + shown;
        return already ? "De-opped " + shown : shown + " is not an operator";
    }

    bool Server::Full() const {
        size_t n = 0;
        for (const auto& [id, s] : sessions)
            if (s->GetState() != Session::State::Closed && !s->Name().empty())
                n++;
        return n > config.maxPlayers;
    }

    void Server::BroadcastArmor(const Session& wearer) {
        for (Session* s : InGamePlayers())
            s->ShowArmor(wearer);
    }

    void Server::OnPlayerJoined(Session& joined) {
        {
            char at[96];
            std::snprintf(at, sizeof at, "(%.1f, %.1f, %.1f)", joined.X(), joined.Y(), joined.Z());
            std::string address = joined.Conn().Describe();
            if (const size_t sp = address.find(' '); sp != std::string::npos)
                address.erase(0, sp + 1);
            LogInfo(joined.Name() + "[/" + address + "] logged in with entity id " +
                    std::to_string(joined.Id()) + " at " + at);
            LogInfo(joined.Name() + " joined the game");
        }
        for (Session* other : PlayersIn(joined.DimensionId())) {
            if (other == &joined)
                continue;
            other->ShowPlayer(joined);
            joined.ShowPlayer(*other);
            other->ShowArmor(joined);
            joined.ShowArmor(*other);
        }
        joined.ShowArmor(joined);
        for (const ItemEntity& item : itemEntities)
            if (item.dimension == joined.DimensionId())
                joined.ShowItem(item);
        MobsIn(joined.DimensionId()).Show(joined);
        SendWorldState(joined);
        plugins->Dispatch<abi::Event::PlayerJoin>({joined.Id(), joined.Name()});
        // Already logged above with the address; tell the players without a second console line.
        for (Session* s : InGamePlayers())
            s->SendRaw("§e" + joined.Name() + " joined the game");
    }

    void Server::OnPlayerLeft(Session& left) {
        LogInfo(left.Name() + " lost connection: " + left.LeaveReason());
        LogInfo(left.Name() + " left the game");
        CloseContainer(left);
        SavePlayer(left);
        for (Session* other : PlayersIn(left.DimensionId()))
            if (other != &left)
                other->HidePlayer(left);
        plugins->Dispatch<abi::Event::PlayerQuit>({left.Id(), left.Name()});
        for (Session* other : InGamePlayers())
            if (other != &left)
                other->SendRaw("§e" + left.Name() + " left the game");
    }

    void Server::HandleChat(Session& from, const std::string& message) {
        if (!message.empty() && message[0] == '/') {
            RunPlayerCommand(from, message);
            return;
        }
        if (plugins->Dispatch<abi::Event::PlayerChat>({from.Id(), from.Name(), message}))
            return;
        const std::string text = plugins->AmendedText("message").value_or(message);
        LogInfo("<" + from.Name() + "> " + text);
        for (Session* s : InGamePlayers())
            s->SendText(1, from.Name(), text);
    }

    namespace {
        void UnknownCommand(const std::string& name, const std::function<void(const std::string&)>& say) {
            say("§cUnknown or incomplete command, see below for error");
            say("§c/" + name + "<--[HERE]");
        }
    }

    void Server::RunPlayerCommand(Session& from, const std::string& line) {
        const std::string trimmed = str::Trim(line);
        LogInfo(from.Name() + " issued server command: " + (trimmed.starts_with("/") ? "" : "/") + trimmed);
        RunCommand(&from, line);
    }

    void Server::RunConsoleCommand(const std::string& line) {
        RunCommand(nullptr, line);
    }

    void Server::RunCommand(Session* from, const std::string& line) {
        std::string amended = line;
        if (HookServerCommand(from, amended))
            return;
        std::string text = str::Trim(amended);
        if (!text.empty() && text[0] == '/')
            text.erase(0, 1);
        if (text.empty())
            return;
        const auto say = [from](const std::string& m) {
            if (from) {
                from->SendRaw(m);
                // The console sees what a player's command did, as "[name: result]".
                if (!m.empty())
                    LogInfo("[" + from->Name() + ": " + m + "]");
            } else {
                LogInfo(m);
            }
        };
        const size_t space = text.find(' ');
        const std::string name = str::Lower(text.substr(0, space));
        const std::string args = space == std::string::npos ? "" : str::Trim(text.substr(space + 1));
        const auto it = commands.find(name);
        if (it == commands.end() || (it->second.operatorOnly && from && !from->Operator() && !executeElevated)) {
            UnknownCommand(name, say);
            return;
        }
        const CommandDef& def = it->second;
        if (!def.plugin.empty()) {
            plugins->DispatchCommand(def.plugin, from ? from->Id() : 0, name, args);
            return;
        }
        MatchResult m = MatchCommand(*this, from, name, def.overloads, args);
        if (!m.ok) {
            say("§c" + m.error);
            if (!m.context.empty())
                say("§c" + m.context);
            return;
        }
        CommandCtx ctx{*this, from, args, m.overload, std::move(m.values)};
        def.handler(ctx);
    }
    void Server::Broadcast(const std::string& text) {
        LogInfo(text);
        for (Session* s : InGamePlayers())
            s->SendRaw(text);
    }

    bool Server::Message(uint64_t player, const std::string& text) {
        if (player == 0) {
            LogInfo(text);
            return true;
        }
        Session* s = FindSession(player);
        if (!s || !s->InGame())
            return false;
        s->SendRaw(text);
        return true;
    }

    bool Server::Kick(uint64_t player, const std::string& reason) {
        Session* s = FindSession(player);
        if (!s)
            return false;
        s->Kick(reason);
        return true;
    }

    void Server::SettleSpawn(int dimension, ChunkPos pos) {
        if (!spawnSettlePending || dimension != kOverworld || pos.x != (spawnX >> 4) || pos.z != (spawnZ >> 4))
            return;
        spawnSettlePending = false;
        // The top block of a column, or kMinY - 1 for an empty (or not loaded) one.
        const auto topOf = [&](int x, int z) {
            for (int y = kMinY + kHeight - 1; y >= kMinY; y--)
                if (BlockAt(dimension, x, y, z) != BlockRegistry::kAir)
                    return y;
            return kMinY - 1;
        };
        // Players start on the ground, not on a tree or in water: the nearest such column of the chunk.
        const auto ground = [&](int x, int z, int y) {
            const std::string& name = BlockRegistry::Instance().Name(BlockAt(dimension, x, y, z));
            for (const char* bad : {"leaves", "_log", "_wood", "water", "lava", "vine", "bamboo", "cactus", "mushroom_block"})
                if (name.find(bad) != std::string::npos)
                    return false;
            return true;
        };
        const int baseX = spawnX & ~15, baseZ = spawnZ & ~15;
        int bestX = spawnX, bestZ = spawnZ, best = -1, bestDistance = 1 << 30;
        for (int x = baseX; x < baseX + 16; x++)
            for (int z = baseZ; z < baseZ + 16; z++) {
                const int t = topOf(x, z);
                const int d = (x - spawnX) * (x - spawnX) + (z - spawnZ) * (z - spawnZ);
                if (t >= kMinY && ground(x, z, t) && d < bestDistance) {
                    bestDistance = d;
                    bestX = x;
                    bestZ = z;
                    best = t;
                }
            }
        const int top = best >= kMinY ? best : topOf(spawnX, spawnZ);
        // A void world (no blocks at all) keeps its spawn.
        if (top < kMinY || (top + 1 == spawnY && bestX == spawnX && bestZ == spawnZ))
            return;
        const int oldX = spawnX, oldZ = spawnZ;
        if (best >= kMinY) {
            spawnX = bestX;
            spawnZ = bestZ;
        }
        const int oldY = spawnY;
        spawnY = top + 1;
        LogInfo("World spawn settled at " + std::to_string(spawnX) + ", " + std::to_string(spawnY) + ", " +
                std::to_string(spawnZ));
        if (storage)
            storage->SaveLevel(CurrentLevelInfo());
        // Players already placed at the old spawn move onto the ground.
        for (Session* s : PlayersIn(kOverworld)) {
            const double feet = s->Y() - 1.62;
            if (std::abs(s->X() - (oldX + 0.5)) < 2.0 && std::abs(s->Z() - (oldZ + 0.5)) < 2.0 &&
                std::abs(feet - oldY) < 4.0)
                s->Teleport(spawnX + 0.5, spawnY + 1.62, spawnZ + 0.5);
        }
    }

    bool Server::Teleport(uint64_t player, double x, double y, double z) {
        Session* s = FindSession(player);
        if (!s || !s->InGame())
            return false;
        s->Teleport(x, y + 1.62, z);
        return true;
    }

    void Server::ApplyBlock(int dimension, int x, int y, int z, uint16_t block, bool placed) {
        const bool listens = plugins->AnyoneListens(abi::Event::BlockChanged);
        ChunkManager& world = World(dimension);
        const uint16_t old = world.GetBlock(x, y, z);
        const std::string before = listens ? BlockRegistry::Instance().Name(old) : std::string();
        if (!world.SetBlock(x, y, z, block)) return;
        // A replaced block actor must not keep its old inventory, including on
        // explosion, fill and plugin writes (not just player mining).
        if (old != block) {
            const int oldKind = ContainerKindOf(BlockRegistry::Instance().Name(old));
            const int newKind = ContainerKindOf(BlockRegistry::Instance().Name(block));
            const bool replaced = oldKind != newKind || ((oldKind == container::Shulker || oldKind == 0) && BlockRegistry::Instance().Name(old) != BlockRegistry::Instance().Name(block));
            if ((container::Persistent(oldKind) || oldKind == container::EnderChest) && replaced)
                DropContainer(dimension, x, y, z);
            if ((container::Automation(newKind) || newKind == container::Shulker) && replaced)
                ContainerAt(dimension, x, y, z);
            if (newKind == 0 && replaced) PairChestAt(dimension,x,y,z);
        }
        // The liquid layer follows the block: water stays where a waterlogged block is removed, and
        // goes where a block that cannot hold water takes its place.
        int liquidChange = -1;
        if (const uint16_t liquid = world.GetLiquid(x, y, z); liquid != BlockRegistry::kAir) {
            if (block == BlockRegistry::kAir) {
                block = liquid;
                world.SetBlock(x, y, z, block);
                world.SetLiquid(x, y, z, BlockRegistry::kAir);
                liquidChange = BlockRegistry::kAir;
            } else if (!waterlog::Holds(block)) {
                world.SetLiquid(x, y, z, BlockRegistry::kAir);
                liquidChange = BlockRegistry::kAir;
            }
        }
        if (dimension == kOverworld && gravityQueue.size() < 65536) {
            const int due = static_cast<int>(TickCount()) + 2;
            gravityQueue.push_back({x, y, z, due});
            gravityQueue.push_back({x, y + 1, z, due});
        }
        // Clients hear of the change at the end of the tick, all of a chunk's changes together.
        QueueBlockUpdate(dimension, x, y, z, block, 0);
        // A piston arm changes the base's block actor, even if the base's
        // runtime block ID is unchanged and the arm lies across a chunk border.
        for(auto changed:{old,block})if(auto h=DecodePiston(changed);h&&h->head) {
            const int bx=x-h->x,by=y-h->y,bz=z-h->z;
            const auto base=world.GetBlock(bx,by,bz);
            if(auto p=DecodePiston(base);p&&!p->head) {
                QueueBlockUpdate(dimension,bx,by,bz,base,0);
                if(auto entry=world.Peek({bx>>4,bz>>4}))++entry->column.version;
            }
        }
        if (liquidChange >= 0)
            QueueBlockUpdate(dimension, x, y, z, static_cast<uint16_t>(liquidChange), 1);
        FluidNeighbourChanged(dimension, x, y, z);
        QueueSupportChecks(dimension, x, y, z);
        RefreshConnectionsAround(dimension, x, y, z);
        RefreshRails(dimension, x, y, z, old, block, placed);
        redstone.NotifyChanged({dimension, x, y, z}, old, block, RedstoneWorld());
        if (listens)
            plugins->Dispatch<abi::Event::BlockChanged>(
                {.x = x, .y = y, .z = z, .from = before, .to = BlockRegistry::Instance().Name(block)});
    }

    Redstone::Access Server::RedstoneWorld() {
        return {
            [this](Redstone::Pos p) -> std::optional<uint16_t> {
                const auto range = RangeOf(p.dimension);
                const ChunkManager* world = LoadedWorld(p.dimension);
                if (!world || p.y < range.minY || p.y > range.MaxY() || !world->Column(p.x >> 4, p.z >> 4))
                    return std::nullopt;
                return world->GetBlock(p.x, p.y, p.z);
            },
            [](uint16_t id) { return id < bedrock::kFloodedBit && bedrock::Blocks::Get().Entry(id).full; },
            [this](Redstone::Pos p, uint16_t id) { ApplyBlock(p.dimension, p.x, p.y, p.z, id); },
            [this](Redstone::Pos p) { return RedstoneAnalog(p); },
            [this](Redstone::Pos p,uint16_t id) {
                const auto* world=LoadedWorld(p.dimension);
                return world && world->GetLiquid(p.x,p.y,p.z)==BlockRegistry::kAir &&
                    ContainerKindOf(BlockRegistry::Instance().Name(id))<0;
            },
            [this](Redstone::Pos p) {
                return RuleValue("tntexplodes")!=0 && MobsIn(p.dimension).SpawnPrimedTnt(p.x+0.5,p.y,p.z+0.5,80)!=nullptr;
            },
            [this](Redstone::Pos p,bool open) {
                const auto block=World(p.dimension).GetBlock(p.x,p.y,p.z);
                const auto name=BlockRegistry::Instance().Name(block);
                const char* sound=name.ends_with("trapdoor")?(open?"TrapdoorOpen":"TrapdoorClose"):
                    name.ends_with("fence_gate")?(open?"FenceGateOpen":"FenceGateClose"):(open?"DoorOpen":"DoorClose");
                for (auto* player:PlayersIn(p.dimension)) player->PlaySound(sound,p.x+0.5,p.y+0.5,p.z+0.5,BlockRegistry::Instance().Hash(block));
            },
            [this](Redstone::Pos p) {
                const auto it=containers.find(container::BlockKey(p.x,p.y,p.z,p.dimension));
                if(it==containers.end())return 0;
                const auto key=ContainerViewKey(it->second);
                int count=0;
                for(auto* viewer:PlayersIn(p.dimension))if(viewer->openContainer==key)++count;
                return std::min(count,15);
            }
        };
    }

    bool Server::RainAt(int dim, double x, double y, double z) const {
        if (dim != kOverworld || !Raining()) return false;
        const auto* world = LoadedWorld(dim);
        if (!world) return false;
        const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
        const auto range = RangeOf(dim);
        const auto* column = world->Column(bx >> 4, bz >> 4);
        if (!column || by < range.minY || !weather::RainBiome(column->BlockNetBiome(bx & 15, std::min(by, range.MaxY()), bz & 15), by)) return false;
        return weather::OpenSky(by, range.MaxY(), [&](int at) {
            return BlockSolid(column->Get(bx & 15, at, bz & 15)) || BlockLiquid(column->Get(bx & 15, at, bz & 15));
        });
    }

    bool Server::WetAt(int dim, double x, double feet, double head, double z) const {
        const auto* world = LoadedWorld(dim);
        if (!world) return false;
        const int bx = static_cast<int>(std::floor(x)), bz = static_cast<int>(std::floor(z));
        const auto* column = world->Column(bx >> 4, bz >> 4);
        if (!column) return false;
        const auto range = RangeOf(dim);
        const auto water = [](uint16_t id) {
            const auto name = BlockRegistry::Instance().Name(id);
            return name == "minecraft:water" || name == "minecraft:flowing_water";
        };
        for (int y = std::max(range.minY, static_cast<int>(std::floor(feet))); y <= std::min(range.MaxY(), static_cast<int>(std::floor(head))); ++y)
            if (water(column->Get(bx & 15, y, bz & 15)) || water(column->GetLiquid(bx & 15, y, bz & 15))) return true;
        return RainAt(dim, x, head, z);
    }

    void Server::WindActivate(int dim, double x, double y, double z) {
        const auto* world = LoadedWorld(dim);
        if (!world) return;
        const auto range = RangeOf(dim);
        // Collect first, so toggling a two-block door cannot affect discovery of its other half.
        std::set<Redstone::Pos> targets;
        constexpr double radius = 2.4;
        for (int bx = static_cast<int>(std::floor(x-radius)); bx <= static_cast<int>(std::floor(x+radius)); ++bx)
            for (int bz = static_cast<int>(std::floor(z-radius)); bz <= static_cast<int>(std::floor(z+radius)); ++bz) {
                const auto* column = world->Column(bx >> 4, bz >> 4);
                if (!column) continue;
                for (int by = std::max(range.minY,static_cast<int>(std::floor(y-radius))); by <= std::min(range.MaxY(),static_cast<int>(std::floor(y+radius))); ++by) {
                    const double dx=bx+0.5-x, dy=by+0.5-y, dz=bz+0.5-z;
                    if (dx*dx+dy*dy+dz*dz > radius*radius) continue;
                    const auto id = column->Get(bx&15,by,bz&15);
                    if (!id) continue;
                    const auto name = BlockRegistry::Instance().Name(id);
                    if (name == "minecraft:lever" || name.ends_with("_button") || name.ends_with("_door") || name.ends_with("trapdoor") || name.ends_with("fence_gate") || name == "minecraft:bell" || name.ends_with("candle") || name.ends_with("candle_cake")) {
                        // Sample the segment without considering the destination block itself.
                        bool blocked=false;
                        const int steps=std::max(1,static_cast<int>(std::ceil(std::sqrt(dx*dx+dy*dy+dz*dz)*8)));
                        for (int step=1;step<steps;++step) {
                            const double t=static_cast<double>(step)/steps;
                            const int sx=static_cast<int>(std::floor(x+dx*t)),sy=static_cast<int>(std::floor(y+dy*t)),sz=static_cast<int>(std::floor(z+dz*t));
                            if (sx==bx && sy==by && sz==bz) break;
                            if (!world->Column(sx>>4,sz>>4) || BlockSolid(world->GetBlock(sx,sy,sz))) { blocked=true;break; }
                        }
                        if (blocked) continue;
                        int lower=by;
                        if (name.ends_with("_door")) for (const auto& [key,value]:BlockRegistry::Instance().States(id))
                            if (key=="upper_block_bit" && std::get_if<bool>(&value) && std::get<bool>(value)) --lower;
                        targets.insert({dim,bx,lower,bz});
                    }
                }
            }
        auto access=RedstoneWorld();
        for (const auto& p:targets) {
            const auto id=access.read(p);
            if (!id) continue;
            const auto name=BlockRegistry::Instance().Name(*id);
            if (name == "minecraft:bell") {
                for (auto* viewer:PlayersIn(dim)) viewer->PlaySound("Bell",p.x+0.5,p.y+0.5,p.z+0.5);
            } else redstone.WindUse(p,TickCount(),access);
        }
    }

    bool Server::UseRedstone(int dimension, int x, int y, int z) {
        return redstone.Use({dimension,x,y,z}, TickCount(), RedstoneWorld());
    }

    void Server::QueueChunkRedstone(int dimension, ChunkPos pos) {
        const auto entry = World(dimension).Peek(pos);
        if (!entry) return;
        const auto range = RangeOf(dimension);
        // Check uniform sections once, and memoize the classification of mixed-section block ids.
        for (int s = range.FirstSection(); s < range.FirstSection() + range.SectionCount(); ++s) {
            const auto& section = entry->column.SectionAt(s);
            if (!section.cells && !redstone.Relevant(section.uniform)) continue;
            for (int x=0; x<16; ++x)
                for (int z=0; z<16; ++z)
                    for (int y=0; y<16; ++y) {
                        const uint16_t id = section.cells ? (*section.cells)[CellIndex(x,y,z)] : section.uniform;
                        if (redstone.Relevant(id)) {
                            const int wx=pos.x*16+x, wy=kMinY+s*16+y, wz=pos.z*16+z;
                            redstone.Notify({dimension,wx,wy,wz});
                            if (redstone.Automation(id)) ContainerAt(dimension,wx,wy,wz);
                        }
                    }
        }
    }

    void Server::QueueBlockUpdate(int dimension, int x, int y, int z, uint16_t block, int layer) {
        const uint64_t chunk = (static_cast<uint64_t>(dimension & 3) << 62) |
                               (static_cast<uint64_t>(static_cast<uint32_t>(x >> 4) & 0x7FFFFFFF) << 31) |
                               static_cast<uint64_t>(static_cast<uint32_t>(z >> 4) & 0x7FFFFFFF);
        auto& list = pendingBlocks[chunk];
        list.dimension = dimension;
        list.chunk = {x >> 4, z >> 4};
        list.changes[{x, y, z, layer}] = block;
    }

    // Sends the tick's block changes: each changed block on its own, or the whole chunk again when
    // much of it changed (one shared, compressed packet instead of hundreds per player).
    void Server::FlushBlockUpdates() {
        if (pendingBlocks.empty())
            return;
        std::array<std::vector<Session*>, kDimensionCount> players;
        for (int d = 0; d < kDimensionCount; d++)
            players[static_cast<size_t>(d)] = PlayersIn(d);
        // Sending a chunk again costs about as much as 1500 single block updates (it is compressed
        // once and shared); single updates cost per player. Whichever is cheaper is used.
        const auto resendWorth = [&](const PendingChunkBlocks& pending) {
            const size_t viewers = players[static_cast<size_t>(std::clamp(pending.dimension, 0, kDimensionCount - 1))].size();
            return pending.changes.size() >= 64 && pending.changes.size() * std::max<size_t>(1, viewers) >= 1500;
        };
        // Chunks to send again are encoded and compressed in parallel first.
        {
            std::vector<std::pair<Session*, std::pair<std::shared_ptr<ChunkEntry>, ChunkPos>>> prepare;
            for (auto& [key, pending] : pendingBlocks) {
                if (!resendWorth(pending))
                    continue;
                ChunkManager* world = LoadedWorld(pending.dimension);
                auto entry = world ? world->Peek(pending.chunk) : nullptr;
                if (!entry)
                    continue;
                for (Session* s : players[static_cast<size_t>(std::clamp(pending.dimension, 0, kDimensionCount - 1))])
                    if (s->HasSent(pending.chunk)) {
                        prepare.push_back({s, {entry, pending.chunk}});
                        break;
                    }
            }
            ParallelPool::Instance().For(prepare.size(), [&](size_t i) {
                prepare[i].first->PrepareChunk(*prepare[i].second.first, prepare[i].second.second);
            });
        }
        for (auto& [key, pending] : pendingBlocks) {
            const auto& viewers = players[static_cast<size_t>(std::clamp(pending.dimension, 0, kDimensionCount - 1))];
            if (viewers.empty())
                continue;
            ChunkManager* world = LoadedWorld(pending.dimension);
            const std::shared_ptr<ChunkEntry> entry = world ? world->Peek(pending.chunk) : nullptr;
            const bool resend = entry && resendWorth(pending);
            for (Session* s : viewers) {
                if (!s->HasSent(pending.chunk))
                    continue;
                if (resend) {
                    s->ResendChunk(*entry, pending.chunk);
                    continue;
                }
                for (const auto& [at, block] : pending.changes)
                    s->SendBlockUpdate(at[0], at[1], at[2], BlockRegistry::Instance().Hash(block),
                                       static_cast<uint32_t>(at[3]));
                if(world)for(const auto& [at,block]:pending.changes)if(at[3]==0) {
                    const int kind=ContainerKindOf(BlockRegistry::Instance().Name(block));
                    if (kind==container::Shulker || kind==container::Crafter || kind==0) SendContainerActor(*s, at[0],at[1],at[2]);
                    if(auto p=DecodePiston(block);p&&!p->head) {
                        nbt::Writer w(nbt::Encoding::Network);
                        WritePistonArm(w,at[0],at[1],at[2],p->sticky,MatchingPistonHead(*p,world->GetBlock(at[0]+p->x,at[1]+p->y,at[2]+p->z)));
                        proto::BlockEntityDataPacket pkt;pkt.position={at[0],at[1],at[2]};pkt.nbt.bytes=std::move(w.Bytes());s->Send(pkt);
                    }
                }
            }
        }
        pendingBlocks.clear();
    }

    void Server::TickGravity() {
        if (gravityQueue.empty())
            return;
        const int now = static_cast<int>(TickCount());
        std::vector<std::array<int, 4>> due;
        std::vector<std::array<int, 4>> later;
        for (const auto& e : gravityQueue)
            (e[3] <= now ? due : later).push_back(e);
        gravityQueue = std::move(later);
        for (const auto& e : due) {
            const int x = e[0], y = e[1], z = e[2];
            if (y <= kMinY || y >= kMinY + kHeight || !chunks->Peek({x >> 4, z >> 4}))
                continue;
            const uint16_t id = chunks->GetBlock(x, y, z);
            if (!FallsWithGravity(id) || !FallingFree(chunks->GetBlock(x, y - 1, z)))
                continue;
            ApplyBlock(kOverworld, x, y, z, BlockRegistry::kAir);
            mobWorld->SpawnFallingBlock(x + 0.5, y, z + 0.5, id);
        }
    }

    void Server::SendBlockTo(Session& to, int x, int y, int z) {
        ChunkManager& w = World(to.DimensionId());
        const auto range = RangeOf(to.DimensionId());
        if (y < range.minY || y > range.MaxY() || !w.Peek({x >> 4, z >> 4}))
            return;
        to.SendBlockUpdate(x, y, z, BlockRegistry::Instance().Hash(w.GetBlock(x, y, z)));
        to.SendBlockUpdate(x, y, z, BlockRegistry::Instance().Hash(w.GetLiquid(x, y, z)), 1);
    }

    abi::Status Server::SetBlock(int x, int y, int z, const std::string& block) {
        if (y < kMinY || y >= kMinY + kHeight)
            return abi::Status::BadArguments;
        const CatalogItem* item = BlockCatalog::Instance().ItemByName(FullBlockName(block));
        const bool air = FullBlockName(block) == "minecraft:air";
        if ((!item || !item->block) && !air)
            return abi::Status::BadArguments;
        if (!chunks->Peek({x >> 4, z >> 4}))
            return abi::Status::Unavailable;
        ApplyBlock(x, y, z, air ? BlockRegistry::kAir : BlockCatalog::Instance().RegistryId(item->blockHash));
        return abi::Status::Ok;
    }

    namespace {
        constexpr int kFaceOffset[6][3] = {{0, -1, 0}, {0, 1, 0},  {0, 0, -1},
                                           {0, 0, 1},  {-1, 0, 0}, {1, 0, 0}};
    }

    bool Server::PlayerBreak(Session& by, int x, int y, int z) {
        const int dim = by.DimensionId();
        ChunkManager& world = World(dim);
        const DimensionRange range = RangeOf(dim);
        if (y < range.minY || y > range.MaxY() || !by.InReach(x, y, z) || !world.Peek({x >> 4, z >> 4})) {
            if (y >= range.minY && y <= range.MaxY())
                by.CorrectBlock(x, y, z);
            return false;
        }
        if (by.Dead() || by.Visitor() || by.GameMode() == 2 || by.Spectator()) {
            by.CorrectBlock(x, y, z);
            return false;
        }
        const uint16_t current = world.GetBlock(x, y, z);
        if (current == BlockRegistry::kAir) {
            by.CorrectBlock(x, y, z);
            return true;
        }
        const std::string name = BlockRegistry::Instance().Name(current);
        if (name == "minecraft:water" || name == "minecraft:flowing_water" || name == "minecraft:lava" ||
            name == "minecraft:flowing_lava" || (!by.Creative() && (name == "minecraft:bedrock" || LootTables::Hardness(name) < 0))) {
            by.CorrectBlock(x, y, z);
            return false;
        }
        if (plugins->AnyoneListens(abi::Event::BlockBreak)) {
            if (plugins->Dispatch<abi::Event::BlockBreak>({by.Id(), x, y, z, name})) {
                by.CorrectBlock(x, y, z);
                return false;
            }
        }
        const bool shulker = ContainerKindOf(name) == container::Shulker;
        if (!shulker) DropContainer(dim, x, y, z);
        if (shulker && by.Creative() && RuleValue("dotiledrops")) DropShulker(dim,x,y,z,current,true);
        if (!by.Creative() && RuleValue("dotiledrops")) {
            const ItemStack& held = by.Inventory().Held();
            const CatalogItem* tool = held.Empty() ? nullptr : BlockCatalog::Instance().ItemById(held.networkId);
            DropBlockLoot(dim, x, y, z, current, tool ? tool->name : std::string(), 0.0f, &by, held.Enchant(18),
                          held.Enchant(16));
        }
        ApplyBlock(dim, x, y, z, BlockRegistry::kAir);
        // Everyone sees the block crumble and hears it, the breaker too (in creative the client
        // shows nothing of its own).
        {
            const int32_t hash = BlockRegistry::Instance().Hash(current);
            for (Session* s : PlayersIn(dim)) {
                s->SendLevelEvent(2001, x + 0.5, y + 0.5, z + 0.5, hash);
                if (s != &by || by.Creative())
                    s->PlaySound("BreakBlock", x + 0.5, y + 0.5, z + 0.5, hash);
            }
        }
        BreakPartner(dim, x, y, z, current);
        OnBlockRemoved(by, dim, x, y, z, name);
        if (!by.Creative())
            by.OnBlockMined(LootTables::Hardness(name));
        return true;
    }

    void Server::DropBlockLoot(int dim, int x, int y, int z, uint16_t block, const std::string& tool,
                               float explosionRadius, Session* by, int fortune, int silkTouch) {
        static std::mt19937 rng{std::random_device{}()};
        const std::string name = BlockRegistry::Instance().Name(block);
        if (ContainerKindOf(name) == container::Shulker) { DropShulker(dim,x,y,z,block,false); return; }
        const LootBlock view = LootTables::ViewOf(name, BlockRegistry::Instance().States(block));
        const std::string key = "blocks/" + view.java;
        std::vector<LootDrop> drops;
        const LootTables& loot = LootTables::Instance();
        if (!LootTables::CanHarvest(name, tool) && explosionRadius <= 0)
            return;
        bedrockloot::Context nativeContext; nativeContext.explosionRadius=explosionRadius;
        nativeContext.difficulty=config.difficulty; nativeContext.killedByPlayer=by!=nullptr;
        if(!bedrockloot::LegacyOverride(key)) {
            if(auto native=bedrockloot::Roll("blocks/"+view.bedrock,nativeContext,rng)) {
                std::uniform_real_distribution<double> jitter(-0.25,0.25);
                for(const auto& stack:*native)SpawnItem(stack,x+.5+jitter(rng),y+.25,z+.5+jitter(rng),jitter(rng)*.4,.2,jitter(rng)*.4,10,dim);
                if(explosionRadius<=0)if(const int xp=LootTables::BlockXp(view.java,silkTouch,rng);xp>0)SpawnXp(dim,x+.5,y+.5,z+.5,xp);
                return;
            }
        }
        if (loot.Has(key)) {
            LootContext ctx;
            ctx.rng = &rng;
            ctx.tool = tool;
            ctx.fortune = fortune;
            ctx.silkTouch = silkTouch;
            ctx.explosionRadius = explosionRadius;
            ctx.block = view;
            ctx.attackerType = by ? "minecraft:player" : "";
            ChunkManager& world = World(dim);
            ctx.neighbor = [&](int dx, int dy, int dz) {
                const int nx = x + dx, ny = y + dy, nz = z + dz;
                const uint16_t id = world.Peek({nx >> 4, nz >> 4}) ? world.GetBlock(nx, ny, nz) : BlockRegistry::kAir;
                return LootTables::ViewOf(BlockRegistry::Instance().Name(id), BlockRegistry::Instance().States(id));
            };
            drops = loot.Roll(key, ctx);
        } else if (const CatalogItem* item = BlockCatalog::Instance().ItemByName(name)) {
            drops.push_back({item->name, 1});
        }
        for (const LootDrop& d : drops) {
            const CatalogItem* item = BlockCatalog::Instance().ItemByName(d.item);
            if (!item)
                continue;
            int left = d.count;
            const int limit = std::max(1, MaxStack(item->networkId));
            while (left > 0) {
                ItemStack drop;
                drop.networkId = item->networkId;
                drop.count = static_cast<uint16_t>(std::min(left, limit));
                left -= drop.count;
                std::uniform_real_distribution<double> jitter(-0.25, 0.25);
                SpawnItem(drop, x + 0.5 + jitter(rng), y + 0.25, z + 0.5 + jitter(rng), jitter(rng) * 0.4, 0.2,
                          jitter(rng) * 0.4, 10, dim);
            }
        }
        if (explosionRadius <= 0)
            if (const int xp = LootTables::BlockXp(view.java, silkTouch, rng); xp > 0)
                SpawnXp(dim, x + 0.5, y + 0.5, z + 0.5, xp);
    }

    void Server::SpawnXp(int dim, double x, double y, double z, int amount) {
        if (amount <= 0)
            return;
        MobsIn(dim).SpawnXpOrbs(x, y, z, amount);
    }

    std::expected<int, abi::Status> Server::GiveItem(uint64_t player, const std::string& itemName,
                                                     int count) {
        Session* s = FindSession(player);
        if (!s || !s->InGame())
            return std::unexpected(abi::Status::NotFound);
        const CatalogItem* item = BlockCatalog::Instance().ItemByName(FullBlockName(itemName));
        if (!item)
            return std::unexpected(abi::Status::BadArguments);
        const int left = s->Inventory().Give(item->networkId, count);
        s->SendInventory();
        return left;
    }

    void Server::BuildItemPackets() {
        BlockCatalog& catalog = BlockCatalog::Instance();
        proto2259::ItemRegistryPacket registry;
        std::unordered_map<std::string, const std::vector<uint8_t>*> components;
        for (const NamedNbt& c : BedrockData::Instance().ItemComponents())
            components[c.name] = &c.nbt;
        for (const CatalogItem& item : catalog.Items()) {
            proto2259::ItemstatesEntry entry;
            entry.name = item.name;
            entry.runtimeId = item.networkId;
            entry.componentBased = item.componentBased;
            entry.version = static_cast<proto2259::ItemstatesEntryVersion>(item.version);
            if (const auto it = components.find(item.name); it != components.end())
                entry.nbt.bytes = *it->second;
            registry.itemstates.push_back(std::move(entry));
        }
        auto creative = BuildCreativeContent(catalog);
        LogInfo("Creative catalog (BDS " + std::string(creative_data::kBdsVersion) + "): " +
                std::to_string(creative.packet.items.size()) + " items, " +
                std::to_string(creative.packet.groups.size()) + " groups");
        if (!creative.missing.empty()) {
            std::string missing;
            for (const auto& name : creative.missing) {
                if (!missing.empty())
                    missing += ", ";
                missing += name;
            }
            LogWarn("Creative catalog entries missing from the active item registry (" +
                    std::to_string(creative.missing.size()) + "): " + missing);
        }
        if (!net::EncodeChecked(registry, itemRegistryBody) || !net::EncodeChecked(creative.packet, creativeBody))
            throw std::runtime_error("Could not encode Bedrock item registry or creative catalog");
        catalog.SetCreativeEntries(std::move(creative.entries));
    }

    abi::Status Server::GetBlock(int x, int y, int z, std::string& block) {
        if (!chunks->Peek({x >> 4, z >> 4}))
            return abi::Status::Unavailable;
        block = BlockRegistry::Instance().Name(chunks->GetBlock(x, y, z));
        return abi::Status::Ok;
    }

    std::string Server::Describe() const {
        return config.name + " (" + std::to_string(sessions.size()) + " connections, " +
               std::to_string(chunks ? chunks->Loaded() : 0) + " chunks)";
    }
}

namespace perlite {
    void Server::InitGameRules() {
        struct Def {
            const char* display;
            bool boolean;
            int value;
        };
        static const Def defs[] = {
            {"commandBlockOutput", true, 1},
            {"commandBlocksEnabled", true, 1},
            {"doDaylightCycle", true, 1},
            {"doEntityDrops", true, 1},
            {"doFireTick", true, 1},
            {"doImmediateRespawn", true, 0},
            {"doInsomnia", true, 1},
            {"doLimitedCrafting", true, 0},
            {"doMobLoot", true, 1},
            {"doMobSpawning", true, 1},
            {"doTileDrops", true, 1},
            {"doWeatherCycle", true, 1},
            {"drowningDamage", true, 1},
            {"fallDamage", true, 1},
            {"fireDamage", true, 1},
            {"freezeDamage", true, 1},
            {"functionCommandLimit", false, 10000},
            {"keepInventory", true, 0},
            {"maxCommandChainLength", false, 65535},
            {"mobGriefing", true, 1},
            {"naturalRegeneration", true, 1},
            {"playersSleepingPercentage", false, 100},
            {"projectilesCanBreakBlocks", true, 1},
            {"pvp", true, 1},
            {"randomTickSpeed", false, 1},
            {"recipesUnlock", true, 1},
            {"respawnBlocksExplode", true, 1},
            {"sendCommandFeedback", true, 1},
            {"showBorderEffect", true, 1},
            {"showCoordinates", true, 0},
            {"showDaysPlayed", true, 0},
            {"showDeathMessages", true, 1},
            {"showTags", true, 1},
            {"spawnRadius", false, 10},
            {"tntExplodes", true, 1},
            {"tntExplosionDropDecay", true, 0},
        };
        for (const Def& d : defs)
            gameRules[str::Lower(d.display)] = {d.display, d.boolean, d.value};
    }

    int Server::RuleValue(const std::string& lowerName) const {
        const auto it = gameRules.find(lowerName);
        return it == gameRules.end() ? 0 : it->second.value;
    }

    bool Server::SetRule(const std::string& lowerName, int value) {
        const auto it = gameRules.find(lowerName);
        if (it == gameRules.end())
            return false;
        it->second.value = it->second.boolean ? (value != 0 ? 1 : 0) : value;
        for (Session* s : InGamePlayers())
            s->SendGameRule(lowerName, it->second.boolean, it->second.value);
        return true;
    }

    void Server::SetDayTime(int64_t ticks) {
        dayTime = std::max<int64_t>(0, ticks);
        for (Session* s : InGamePlayers())
            s->SendTime(static_cast<int32_t>(dayTime % 2147483647));
    }

    void Server::SetWeather(const std::string& kind, int durationTicks) {
        raining = kind != "clear";
        thundering = kind == "thunder";
        weatherTicks = durationTicks;
        for (Session* s : InGamePlayers())
            s->SendWeather(raining, thundering);
    }

    void Server::SetWorldSpawn(int x, int y, int z) {
        spawnX = x;
        spawnY = y;
        spawnZ = z;
        for (Session* s : InGamePlayers())
            s->SendSpawnPosition(x, y, z, true);
    }

    void Server::SendWorldState(Session& to) {
        to.SendWeather(raining, thundering);
        for (const auto& [key, rule] : gameRules)
            to.SendGameRule(key, rule.boolean, rule.value);
    }

    void Server::DrainLocate() {
        std::vector<std::pair<uint64_t, std::string>> done;
        {
            std::lock_guard<std::mutex> lock(locateMutex);
            done.swap(locateDone);
        }
        for (auto& [id, text] : done) {
            locating.erase(id);
            if (id == 0) {
                LogInfo(text);
            } else if (Session* s = FindSession(id); s && s->InGame()) {
                s->SendRaw(text);
            }
        }
    }

    void Server::TickWeather() {
        const bool cycle = RuleValue("doweathercycle") != 0;
        if (weatherTicks > 0) {
            if (--weatherTicks > 0)
                return;
            if (!cycle) {
                if (raining || thundering)
                    SetWeather("clear", 0);
                return;
            }
            std::uniform_int_distribution<int> clearSpell(12000, 180000), wetSpell(12000, 24000), roll(0, 99);
            if (raining || thundering)
                SetWeather("clear", clearSpell(worldRng));
            else
                SetWeather(roll(worldRng) < 30 ? "thunder" : "rain", wetSpell(worldRng));
            return;
        }
        if (!cycle)
            return;
        std::uniform_int_distribution<int> clearSpell(12000, 180000), wetSpell(12000, 24000);
        weatherTicks = raining || thundering ? wetSpell(worldRng) : clearSpell(worldRng);
    }

    void Server::TickSleep() {
        const auto players = InGamePlayers();
        if (players.empty()) {
            sleepTicks = 0;
            return;
        }
        int sleeping = 0, counted = 0;
        for (Session* s : players) {
            if (s->Spectator() || s->DimensionId() != kOverworld)
                continue;
            counted++;
            if (s->Sleeping())
                sleeping++;
        }
        const int percent = std::clamp(RuleValue("playerssleepingpercentage"), 0, 100);
        const int needed = std::max(1, (counted * percent + 99) / 100);
        if (counted == 0 || sleeping < needed) {
            sleepTicks = 0;
            return;
        }
        if (++sleepTicks < 100)
            return;
        sleepTicks = 0;
        const int64_t day = dayTime / 24000;
        SetDayTime((day + 1) * 24000);
        if (raining || thundering)
            SetWeather("clear", 0);
        for (Session* s : players)
            if (s->Sleeping())
                s->WakeUp();
    }
}
