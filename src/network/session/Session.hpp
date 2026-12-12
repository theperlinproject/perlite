#pragma once
#include <atomic>
#include "protocol/NbtTree.hpp"
#include "network/PacketCipher.hpp"
#include "world/inventory/Inventory.hpp"
#include "network/Batch.hpp"
#include "network/Connection.hpp"
#include "world/level/chunk/Chunk.hpp"
#include "world/actor/item/ItemEntity.hpp"
#include "world/actor/ActorManager.hpp"

#include <chrono>
#include <memory>
#include <span>
#include <utility>
#include <string>
#include <unordered_set>
#include <vector>

#include "protocol/Packets.hpp"

#include <climits>
#include <map>
#include <set>

namespace perlite {
    struct ChunkEntry;

    class Server;

    class Session {
    public:
        // Packets the encoder refused (a field that does not match the protocol). Tests assert 0.
        static std::atomic<int>& MalformedSends() {
            static std::atomic<int> count{0};
            return count;
        }
        enum class State : uint8_t {
            AwaitSettings,
            AwaitLogin,
            AwaitHandshake,
            ResourcePacks,
            ResourceStack,
            Loading,
            InGame,
            Closing,
            Closed
        };

        Session(Server& server, std::shared_ptr<Connection> connection, uint64_t runtimeId);
        ~Session();

        void OnMessage(std::span<const uint8_t> wire);
        void Tick(uint64_t tick);
        void OnEmbeddedPause(bool paused);

        template <class P> void Send(const P& packet);
        void SendText(uint8_t type, const std::string& source, const std::string& message);
        void SendRaw(const std::string& message);
        void Kick(const std::string& reason);
        void Teleport(double x, double y, double z);
        void Teleport(double x, double y, double z, float yawDegrees, float pitchDegrees);
        void Close();

        uint64_t Id() const { return runtimeId; }
        const std::string& Name() const { return name; }
        // Why the player went: "Disconnected", "Timed out", or a kick message. Logged on leave.
        const std::string& LeaveReason() const { return leaveReason; }
        const std::string& Xuid() const { return xuid; }
        State GetState() const { return state; }
        bool InGame() const { return state == State::InGame; }
        bool IsClosed() const { return state == State::Closed; }
        bool Operator() const { return isOperator; }
        bool Visitor() const { return isVisitor; }
        int DimensionId() const { return dimension; }
        void SwitchDimension(int dimension, double x, double y, double z);
        int portalTicks = 0;
        int portalCooldown = 0;
        double X() const { return posX; }
        double Y() const { return posY; }
        double Z() const { return posZ; }
        int ChunkRadius() const { return radius; }
        std::optional<ChunkPos> ChunkFlightLead() const;
        const Connection& Conn() const { return *connection; }
        const proto2259::Skin& GetSkin() const;
        const std::array<uint8_t, 16>& UuidBytes() const { return uuid; }

        void ShowPlayer(const Session& other);
        void ShowArmor(const Session& wearer);
        bool EquipHeldArmor();
        void HidePlayer(const Session& other);
        void SendBlockUpdate(int x, int y, int z, int32_t networkId, uint32_t layer = 0);
        void ShowItem(const ItemEntity& item);
        void HideItem(uint64_t id);
        void PlaySound(const std::string& sound, double x, double y, double z, int extra = -1);
        void SendLevelEvent(int event, double x, double y, double z, int data = 0);
        void SendBlockEvent(int x, int y, int z, int type, int data);
        void PunchBlock(int x, int y, int z, int face);
        void MoveItem(const ItemEntity& item);
        void TakeItem(uint64_t itemId, uint64_t takerRuntimeId);
        void ShowMob(const Mob& mob);
        // A packet encoded once and queued for many players (entity moves go to everyone alike).
        struct Encoded {
            uint32_t id = 0;
            std::vector<uint8_t> body;
        };
        static Encoded EncodeMoveMob(const Mob& mob);
        static Encoded EncodeMobMotion(const Mob& mob, uint64_t tick);
        void SendEncoded(const Encoded& packet) {
            if (!packet.body.empty())
                Queue(packet.id, packet.body);
        }
        void MoveMob(const Mob& mob);
        void MobData(const Mob& mob);
        void MobHeldItem(const Mob& mob);
        void MobHealth(const Mob& mob);
        void MobMotion(const Mob& mob);
        void MobEvent(uint64_t id, int event, int data);
        // The boss bar of an entity: type 0 show, 2 hide, 4 health (progress 0..1).
        void BossBar(uint64_t entity, int type, const std::string& title, float progress);
        void ShowCredits();
        void SendEnchantOffers();
        // A message to this player's client mods on a mod channel (rides on a script message).
        void SendModChannel(const std::string& channel, const std::string& body);
        uint32_t contentClientRevision = 0;
        bool contentClient = false; // a client mod for content said hello
        void CritAnimation(uint64_t id);
        enum class DamageCause : uint8_t {
            Generic,
            Mob,
            Player,
            Projectile,
            Explosion,
            Fall,
            Void,
            Lava,
            Fire,
            Burning,
            Drowning,
            Starving,
            Suffocation,
            Cactus,
            Magma,
            BerryBush,
            Poison,
            Wither,
            Magic,
            FallingBlock,
            Kill
        };
        void Hurt(float amount, double fromX, double fromZ);
        bool Damage(float amount, DamageCause cause, double fromX, double fromZ, const std::string& source = {},
                    Session* attacker = nullptr, float knockback = 0.4f, bool piercesShield = false);
        void Kill();
        bool Dead() const { return dead; }
        float Health() const { return health; }
        float MaxHealth() const;
        void Heal(float amount);
        int Food() const { return food; }
        float Saturation() const { return saturation; }
        void SetFood(int value, float sat);
        void Exhaust(float amount);
        void OnBlockMined(float hardness);
        int XpLevel() const { return xpLevel; }
        float XpProgress() const { return xpProgress; }
        void AddExperience(int points);
        void AddLevels(int levels);
        void AddEffect(int id, int amplifier, int ticks, bool particles = true, bool ambient = false);
        bool RemoveEffect(int id);
        void ClearEffects();
        int EffectLevel(int id) const;
        bool OnGround() const { return onGround; }
        bool Sprinting() const { return sprinting; }
        float FallDistance() const { return fallDistance; }
        int ArmorValue() const;
        void DamageHeld(int amount);
        bool Shielding(double fromX, double fromZ) const;
        void OpenWindow(int window, proto2259::WindowType type, int x, int y, int z);
        void SendWindowContents(proto2259::ContainerSlotType type, const std::vector<ItemStack>& slots);
        void SendWindowData(int property, int value);
        void CloseWindowFromServer();
        int OpenWindowId() const { return openWindow; }
        void ClearWindow() { openWindow = -1; }
        int64_t openContainer = INT64_MIN;
        bool Sneaking() const { return sneaking; }
        float Yaw() const { return yaw; }
        float Pitch() const { return pitch; }
        void SendMove(const Session& other, uint8_t mode);
        bool WantsChunk(ChunkPos pos) const;
        bool HasSent(ChunkPos pos) const { return sent.contains(pos); }
        PlayerInventory& Inventory() { return inventory; }
        bool Creative() const { return creative; }
        int GameMode() const { return gameMode; }
        bool Spectator() const { return gameMode == 6; }
        int FlySpeedLevel() const { return flySpeedLevel; }
        bool SetFlySpeedLevel(int level);
        void SendActionBar(const std::string& text);
        void SendTime(int32_t ticks);
        void SendWeather(bool rain, bool thunder);
        void SendGameRule(const std::string& lowerName, bool boolean, int value);
        void SendSpawnPosition(int x, int y, int z, bool world);
        void SendDifficulty(int difficulty);
        void SendTitle(int type, const std::string& text, int fadeIn = 10, int stay = 70, int fadeOut = 20);
        void SetGameMode(int mode);
        void SetOperator(bool op);
        void SendInventory();
        void SwapOffhand();
        const ItemStack& LastAttackItem() const { return lastAttackItem; }
        void SendSlot(int slot);
        void SendHeldSlot();
        void SendHeldSelection();
        void CorrectBlock(int x, int y, int z);
        bool InReach(int x, int y, int z) const;
        bool TakeMoved() { return std::exchange(moved, false); }

        struct EffectState {
            int id = 0, amplifier = 0, ticks = 0;
            bool particles = true, ambient = false;
        };
        std::vector<EffectState> Effects() const;
        float Absorption() const { return absorption; }
        void SetHealth(float value);
        void SetVelocity(double x, double y, double z);
        void LaunchFromWind(double x, double y, double z);
        void CompleteMaceSmash(const ItemStack& held);
        bool ThrowHeld();
        // Sends a chunk the player already has again, after many of its blocks changed at once.
        void ResendChunk(ChunkEntry& entry, ChunkPos pos) { SendChunk(entry, pos); }
        void PrepareChunk(ChunkEntry& entry, ChunkPos pos);
        void SetOnFire(int seconds) {
            fireTicks = std::max(fireTicks, seconds * 20);
            dataDirty = true;
        }
        void SetSpawnPoint(int x, int y, int z);
        void Transfer(const std::string& host, uint16_t port);
        uint32_t ShowForm(const std::string& json);
        void PlaySoundTo(const std::string& sound, double x, double y, double z, float volume, float pitch);
        void SpawnParticle(const std::string& particle, double x, double y, double z);
        const std::string& Address() const { return address; }
        std::string RemoteAddress() const { return connection->RemoteIp(); }
        std::set<std::string>& Tags() { return tags; }
        void StopSound(const std::string& sound);
        bool Sleeping() const { return sleeping; }
        bool StartSleeping(int x, int y, int z);
        void WakeUp();

    private:
        void Dispatch(uint32_t id, std::span<const uint8_t> body);
        void Queue(uint32_t id, const std::vector<uint8_t>& body);
        void Flush();
        void SendImmediate(uint32_t id, const std::vector<uint8_t>& body);

        void OnRequestSettings(std::span<const uint8_t> body);
        void OnLogin(std::span<const uint8_t> body);
        void OnClientHandshake();

    public:
        std::string StorageId() const;
        nbt::Value SaveState() const;
        void LoadState(const nbt::Value& root);

    private:
        void OnPackChunkRequest(std::span<const uint8_t> body);
        void CompleteLogin();
        void SendResourcePacks();
        void OnPackResponse(std::span<const uint8_t> body);
        void OnChunkRadius(std::span<const uint8_t> body);
        void OnInitialized();
        void OnText(std::span<const uint8_t> body);
        void OnCommand(std::span<const uint8_t> body);
        void OnAuthInput(std::span<const uint8_t> body);
        void OnMovePlayer(std::span<const uint8_t> body);
        void OnStackRequest(std::span<const uint8_t> body);
        void HandleStackRequests(std::span<const proto2259::ItemStackRequest> requests);
        void ResyncStackWindows();
        void HandleItemUse(const proto2259::TransactionUseItem& use);
        void CorrectItemUse(const proto2259::TransactionUseItem& use);
        void SelectHotbar(int slot);
        void OnMobEquipment(std::span<const uint8_t> body);
        void OnTransaction(std::span<const uint8_t> body);
        void OnPlayerAction(std::span<const uint8_t> body);
        void OnPickBlock(std::span<const uint8_t> body);
        void OnInteract(std::span<const uint8_t> body);
        void OnContainerClose(std::span<const uint8_t> body);
        void OnAnimate(std::span<const uint8_t> body);
        void OnPlayerSkin(std::span<const uint8_t> body);
        void OnTickSync(std::span<const uint8_t> body);
        void OnLatency(std::span<const uint8_t> body);
        void OnEmote(std::span<const uint8_t> body);
        void OnSound(std::span<const uint8_t> body);
        void OnRespawn(std::span<const uint8_t> body);
        void OnFormResponse(std::span<const uint8_t> body);

        void SendStartGame();
        void SurvivalTick();
        void MovementTick(const proto2259::PlayerAuthInputPacket& in, double previousY);
        void HandleBlockActions(const proto2259::PlayerAuthInputPacket& in);
        void StartBreaking(int x, int y, int z, int face);
        void StopBreaking();
        void FinishBreaking(int x, int y, int z);
        void SetSprinting(bool value);
        void BreakingTick();
        double BreakProgressPerTick(const std::string& block) const;
        void BroadcastBreakEvent(int event, int x, int y, int z, int data) const;
        void FoodTick();
        void EffectTick();
        void EnvironmentTick();
        void FinishUsing();
        void StartUsing();
        void StopUsing();
        void ReleaseBow();
        void FinishCrossbowLoad(bool heldInput);
        bool FireCrossbow();
        void ReleaseTrident();
        void SendEffect(int id, int event);
        void SendSelfData();
        void SendArmorSlot(int slot);
        void DamageArmor(float amount);
        void Die(DamageCause cause, const std::string& source);
        std::string BlockNameAt(double x, double y, double z) const;
        float AttackDamage(const ItemStack& held) const;
        void AttackPlayer(Session& victim, const ItemStack& held, float damage);
        void SendAbilities();
        void SendAttributes();
        void SendCommands();
        void SendWorldSetup();
        void StreamChunks();
        void SendChunk(ChunkEntry& entry, ChunkPos pos);
        void PublishCenter(bool force);
        void SetPosition(double x, double y, double z, float pitchValue, float yawValue);

        Server& server;
        std::shared_ptr<Connection> connection;
        BatchCodec codec;
        PacketCipher cipher;
        std::string clientKey;
        State state = State::AwaitSettings;
        std::vector<uint8_t> outgoing;

        uint64_t runtimeId;
        std::string name, xuid;
        std::string leaveReason = "Disconnected";
        // BuildPlatform from the client's DeviceOS; 0 is not a valid value, -1 means Unknown.
        int32_t buildPlatform = -1;
        std::array<uint8_t, 16> uuid{};
        std::unique_ptr<proto2259::Skin> skin;
        bool isOperator = false;
        bool isVisitor = false;
        int flySpeedLevel = 1;
        bool creative = false;
        int gameMode = 0;
        PlayerInventory inventory;
        float health = 20.0f;
        float absorption = 0.0f;
        int food = 20;
        float saturation = 5.0f;
        float exhaustion = 0.0f;
        int foodTimer = 0;
        int xpLevel = 0;
        float xpProgress = 0.0f;
        int xpTotal = 0;
        struct ActiveEffect {
            int amplifier = 0;
            int ticks = 0;
            bool particles = true;
            bool ambient = false;
        };
        std::map<int, ActiveEffect> effects;
        int invulnerable = 0;
        float lastHurt = 0.0f;
        float fallDistance = 0.0f;
        bool windFallProtected = false;
        double windLaunchY = 0.0;
        bool onGround = true;
        bool sprinting = false;
        bool swimming = false;
        bool gliding = false;
        bool flying = false;
        bool jumping = false;
        int air = 300;
        int fireTicks = 0;
        int envTicks = 0;
        int useTicks = -1;
        uint64_t pearlReadyAt = 0, windReadyAt = 0, crossbowReadyAt = 0;
        bool crossbowAwaitRelease = false;
        int useSlot = -1;
        int16_t useItem = 0;
        int32_t useStackId = 0;
        uint16_t useMeta = 0;
        struct HandScope {
            HandScope(Session& s, bool off);
            ~HandScope();
            HandScope(const HandScope&) = delete;
            HandScope& operator=(const HandScope&) = delete;
            Session& self;
            bool was;
            bool on;
        };
        bool useOff = false;
        bool shieldUp = false;
        bool shieldOff = false;
        ItemStack lastAttackItem;
        bool attributesDirty = false;
        bool dataDirty = false;
        int lastAirSent = 300;
        bool lastFireSent = false;
        double lastMoveX = 0, lastMoveZ = 0;
        bool sneaking = false;
        int openWindow = -1;
        proto2259::WindowType openType = proto2259::WindowType::Inventory;
        bool dead = false;
        bool sleeping = false;
        int bedX = 0, bedY = 0, bedZ = 0;
        bool hasSpawnPoint = false;
        int spawnPointX = 0, spawnPointY = 0, spawnPointZ = 0;
        uint32_t nextFormId = 1;
        std::unordered_set<uint32_t> openForms;
        std::string address;
        std::set<std::string> tags;
        static constexpr int kPacketsPerSecond = 1500;
        std::chrono::steady_clock::time_point rateWindow = std::chrono::steady_clock::now();
        int rateCount = 0;
        int rateStrikes = 0;
        double lastHookX = 0, lastHookY = 0, lastHookZ = 0;
        struct BreakProgress {
            bool active = false;
            int x = 0, y = 0, z = 0;
            double speed = 0;
            double progress = 0;
            int punches = 0;
            uint16_t block = 0;
        } breaking;

        double posX = 0.5, posY = 0, posZ = 0.5;
        uint64_t inputTick = 0;
        // Last accepted nonzero movement/action tick; zero is used by legacy test clients.
        uint64_t lastAuthInputTick = 0;
        std::vector<proto2259::ItemStackResponsesEntry> recentStackResponses;
        int dimension = kOverworld;
        bool awaitingDimensionAck = false;
        std::chrono::steady_clock::time_point dimensionChangedAt;
        float pitch = 0, yaw = 0;
        int32_t radius = 0;
        ChunkPos center{0, 0};
        bool centerSent = false;
        int streamRadius = 0;
        size_t streamCursor = 0;
        std::vector<ChunkPos> streamOffsets;
        double streamMotionX = 0, streamMotionZ = 0;
        bool spawnSent = false;
        bool moved = false;
        std::unordered_set<ChunkPos, ChunkPosHash> sent;
        std::chrono::steady_clock::time_point lastPacket = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point lastActive = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point lastHeartbeat = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point stateSince = std::chrono::steady_clock::now();
    };
}
