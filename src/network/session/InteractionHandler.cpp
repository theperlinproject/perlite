#include "network/session/SessionInternal.hpp"
#include "world/actor/projectile/ProjectileRules.hpp"
#include "world/actor/projectile/Fishing.hpp"
#include "network/session/GameplayRules.hpp"
#include "world/inventory/RangedWeapons.hpp"
#include "world/inventory/Durability.hpp"
#include "world/actor/projectile/PotionEffects.hpp"

namespace perlite {
    bool Session::InReach(int x, int y, int z) const {
        const double dx = x + 0.5 - posX, dy = y + 0.5 - posY, dz = z + 0.5 - posZ;
        return dx * dx + dy * dy + dz * dz <= 12.0 * 12.0;
    }

    void Session::OnInteract(std::span<const uint8_t> body) {
        proto::InteractPacket i;
        if (!Decode(body, i) || state != State::InGame)
            return;
        if (i.actionId == proto::InteractPacketActionId::OpenInventory) {
            proto::ContainerOpenPacket open;
            open.windowId = proto::WindowID::Inventory;
            open.windowType = proto::WindowType::Inventory;
            open.coordinates = {static_cast<int32_t>(std::floor(posX)),
                                static_cast<int32_t>(std::floor(posY)),
                                static_cast<int32_t>(std::floor(posZ))};
            open.runtimeEntityId = -1;
            Send(open);
        }
    }

    void Session::OnPlayerAction(std::span<const uint8_t> body) {
        proto::PlayerActionPacket a;
        if (!Decode(body, a) || state != State::InGame)
            return;
        const auto& pos = a.position;
        if (a.action == proto::Action::DimensionChangeAck) {
            awaitingDimensionAck = false;
            return;
        }
        if (server.EmbeddedPaused())
            return;
        switch (a.action) {
        case proto::Action::SwapOffhand:
            SwapOffhand();
            break;
        case proto::Action::StartSprint:
        case proto::Action::StopSprint:
            SetSprinting(a.action == proto::Action::StartSprint);
            break;
        case proto::Action::Swimming:
        case proto::Action::StopSwimming:
            swimming = a.action == proto::Action::Swimming;
            dataDirty = true;
            break;
        case proto::Action::StartGlide:
        case proto::Action::StopGlide:
            gliding = a.action == proto::Action::StartGlide;
            dataDirty = true;
            break;
        case proto::Action::Jump:
            Exhaust(sprinting ? 0.2f : 0.05f);
            break;
        case proto::Action::StopSleeping:
            WakeUp();
            break;
        case proto::Action::StartBreak:
            if (creative)
                FinishBreaking(pos.x, pos.y, pos.z);
            else
                StartBreaking(pos.x, pos.y, pos.z, a.face);
            break;
        case proto::Action::AbortBreak:
        case proto::Action::StopBreak:
            StopBreaking();
            break;
        case proto::Action::CrackBreak:
        case proto::Action::ContinueBreak:
            if (!creative) {
                StartBreaking(pos.x, pos.y, pos.z, a.face);
                if (breaking.active)
                    PunchBlock(pos.x, pos.y, pos.z, a.face);
            }
            break;
        case proto::Action::PredictBreak:
            FinishBreaking(pos.x, pos.y, pos.z);
            break;
        case proto::Action::CreativePlayerDestroyBlock:
            if (creative)
                FinishBreaking(pos.x, pos.y, pos.z);
            break;
        default:
            break;
        }
    }

    void Session::OnTransaction(std::span<const uint8_t> body) {
        proto::InventoryTransactionPacket t;
        if (!Decode(body, t) || state != State::InGame)
            return;
        if (t.transaction.transactionType == proto::TransactionTransactionType::Normal) {
            // Throwing the held item (Q outside the inventory screen) arrives as a normal transaction: an
            // inventory slot that loses items plus a world-interaction action carrying what was thrown.
            if (isVisitor || dead || gameMode == 6 || awaitingDimensionAck) {
                SendInventory();
                return;
            }
            const proto::TransactionActionsEntry* fromSlot = nullptr;
            const proto::TransactionActionsEntry* thrown = nullptr;
            for (const proto::TransactionActionsEntry& a : t.transaction.actions) {
                if (a.sourceType == proto::TransactionActionsEntrySourceType::WorldInteraction && a.flags.value_or(0) == 0)
                    thrown = &a;
                else if (a.sourceType == proto::TransactionActionsEntrySourceType::Container && a.windowId.value_or(-1) == 0)
                    fromSlot = &a;
            }
            if (!thrown || !fromSlot || fromSlot->slot >= PlayerInventory::kMainSlots || thrown->newItem.count == 0) {
                SendInventory();
                return;
            }
            ItemStack& slot = inventory.main[fromSlot->slot];
            const int count = thrown->newItem.count;
            const auto& old = fromSlot->oldItem;
            const auto& next = fromSlot->newItem;
            const int remaining = static_cast<int>(slot.count) - count;
            if (slot.Empty() || slot.networkId != thrown->newItem.networkId || slot.meta != thrown->newItem.metadata ||
                old.networkId != slot.networkId || old.count != slot.count || old.metadata != slot.meta ||
                (old.stackId && *old.stackId != slot.stackId) || remaining < 0 ||
                (remaining == 0 ? next.networkId != 0 || next.count != 0 :
                    next.networkId != slot.networkId || next.metadata != slot.meta || next.count != remaining)) {
                SendInventory();
                return;
            }
            ItemStack drop = slot;
            drop.count = static_cast<uint16_t>(count);
            // Cancel the requested drop before touching the source slot. Returning the
            // item to an arbitrary free inventory slot is not equivalent to a rollback.
            if (server.HookItemDrop(*this, drop)) { SendInventory(); return; }
            slot.count = static_cast<uint16_t>(slot.count - count);
            if (slot.count == 0)
                slot = ItemStack{};
            lastActive = std::chrono::steady_clock::now();
            server.DropFromPlayer(*this, drop, false);
            SendInventory();
            return;
        }
        if (t.transaction.transactionType == proto::TransactionTransactionType::InventoryMismatch) {
            SendInventory();
            return;
        }
        if (t.transaction.transactionType == proto::TransactionTransactionType::ItemUseOnEntity) {
            const auto* on = std::get_if<proto::TransactionTransactionDataCase1>(&t.transaction.transactionData);
            if (!on || isVisitor || gameMode == 6 || dead || awaitingDimensionAck)
                return;
            lastActive = std::chrono::steady_clock::now();
            if (on->hotbarSlot < 0 || on->hotbarSlot >= PlayerInventory::kHotbar) { SendInventory(); return; }
            SelectHotbar(on->hotbarSlot);
            HandScope hand(*this, on->hand == 1);
            if (!inventory.MatchesHeld(on->heldItem)) { SendInventory(); return; }
            if (on->actionType == proto::TransactionTransactionDataCase1ActionType::Attack) {
                const ItemStack held = inventory.Held();
                lastAttackItem = held;
                float damage = AttackDamage(held);
                if (ItemNameOf(held.networkId)=="minecraft:trident" && held.Enchant(29)>0) {
                    bool wet=false;
                    if (auto* victim=server.FindSession(on->entityRuntimeId);victim && victim->DimensionId()==dimension)
                        wet=server.WetAt(dimension,victim->X(),victim->Y()-1.62,victim->Y(),victim->Z());
                    else if (auto* mob=server.MobsIn(dimension).Find(on->entityRuntimeId);mob && mob->kind==actorkind::Mob)
                        wet=server.WetAt(dimension,mob->x,mob->y,mob->y+MobRegistry::Instance().BodyOf(*mob).height,mob->z);
                    damage=projectile_rules::TridentDamage(damage,held.Enchant(29),wet);
                }
                if (server.HookPlayerAttack(*this, on->entityRuntimeId, damage))
                    return;
                if (Session* victim = server.FindSession(on->entityRuntimeId)) {
                    AttackPlayer(*victim, held, damage);
                    return;
                }
                const bool crit = !onGround && fallDistance > 0.0f && !swimming && !gliding && !flying;
                if (!std::isfinite(damage) || damage <= 0) return;
                if (server.MobsIn(dimension).Attack(*this, on->entityRuntimeId, damage,
                        (sprinting ? 0.9f : 0.4f) + 0.5f * std::max(0, held.Enchant(12)))) {
                    if (const int fire = held.Enchant(13); fire > 0) {
                        if (Mob* mob = server.MobsIn(dimension).Find(on->entityRuntimeId); mob && !mob->deathTime) {
                            mob->burning = true;
                            mob->burnTicks = std::max(mob->burnTicks, 80 * fire);
                        }
                    }
                    Exhaust(0.1f);
                    if (crit)
                        for (Session* s : server.PlayersIn(dimension))
                            s->CritAnimation(on->entityRuntimeId);
                    const std::string n = held.Empty() ? std::string() : ItemNameOf(held.networkId);
                    if (n.ends_with("_sword") || n == "minecraft:trident" || n == "minecraft:mace")
                        DamageHeld(1);
                    else if (n.ends_with("_axe") || n.ends_with("_pickaxe") || n.ends_with("_shovel") || n.ends_with("_hoe"))
                        DamageHeld(2);
                    CompleteMaceSmash(held);
                    SetSprinting(false);
                }
            } else {
                server.MobsIn(dimension).Interact(*this, on->entityRuntimeId);
            }
            return;
        }
        if (t.transaction.transactionType == proto::TransactionTransactionType::ItemRelease) {
            const auto* release = std::get_if<proto::TransactionTransactionDataCase2>(&t.transaction.transactionData);
            if (!release || dead || isVisitor || gameMode == 6 || awaitingDimensionAck)
                return;
            if (shieldUp) {
                shieldUp = false;
                dataDirty = true;
            }
            crossbowAwaitRelease = false;
            HandScope hand(*this, useTicks >= 0 ? useOff : release->hand == 1);
            if (useTicks >= 0 && (inventory.selected != useSlot || inventory.Held().Empty() ||
                    inventory.Held().networkId != useItem || inventory.Held().stackId != useStackId ||
                    inventory.Held().meta != useMeta)) {
                StopUsing();
                SendHeldSlot();
                return;
            }
            if (useTicks >= 0 && ItemNameOf(useItem) == "minecraft:bow") {
                ReleaseBow();
            } else if (useTicks >= 0 && ItemNameOf(useItem) == "minecraft:crossbow") {
                FinishCrossbowLoad(false);
            } else if (useTicks >= 0 && ItemNameOf(useItem) == "minecraft:trident") {
                ReleaseTrident();
            } else if (release->actionType == proto::TransactionTransactionDataCase2ActionType::Consume && useTicks >= 0) {
                const FoodInfo* f = FoodOf(ItemNameOf(useItem));
                if (f && useTicks >= f->ticks - 6)
                    FinishUsing();
                else
                    StopUsing();
            } else {
                StopUsing();
            }
            return;
        }
        if (t.transaction.transactionType != proto::TransactionTransactionType::ItemUse)
            return;
        const auto* use = std::get_if<proto::TransactionUseItem>(&t.transaction.transactionData);
        if (use)
            HandleItemUse(*use);
    }

    void Session::CorrectItemUse(const proto::TransactionUseItem& use) {
        const auto& at = use.blockPosition;
        // Guard the coordinate additions even when the packet itself is invalid.
        if ((use.actionType == proto::TransactionUseItemActionType::ClickBlock ||
             use.actionType == proto::TransactionUseItemActionType::BreakBlock) &&
            std::abs(static_cast<int64_t>(at.x)) <= 30000001 && std::abs(static_cast<int64_t>(at.z)) <= 30000001 &&
            std::abs(static_cast<int64_t>(at.y)) <= 100001) {
            CorrectBlock(at.x, at.y, at.z);
            static constexpr int offset[6][3] = {{0,-1,0},{0,1,0},{0,0,-1},{0,0,1},{-1,0,0},{1,0,0}};
            if (use.actionType == proto::TransactionUseItemActionType::ClickBlock && use.face < 6) {
                const int x = at.x + offset[use.face][0], y = at.y + offset[use.face][1], z = at.z + offset[use.face][2];
                CorrectBlock(x, y, z);
                CorrectBlock(x, y + 1, z);
            }
        }
        SendInventory();
    }

    void Session::HandleItemUse(const proto::TransactionUseItem& use) {
        if (dead || awaitingDimensionAck || isVisitor || gameMode == 6 ||
            use.hotbarSlot < 0 || use.hotbarSlot >= PlayerInventory::kHotbar) {
            CorrectItemUse(use);
            return;
        }
        const bool offhand = use.hand == proto::TransactionUseItemHand::OffHand &&
                             use.actionType != proto::TransactionUseItemActionType::BreakBlock;
        if (!offhand)
            SelectHotbar(use.hotbarSlot);
        const auto& at = use.blockPosition;
        lastActive = std::chrono::steady_clock::now();
        HandScope hand(*this, offhand);
        if (!inventory.MatchesHeld(use.heldItem)) {
            CorrectItemUse(use);
            return;
        }
        const auto action = use.actionType;
        if (action == proto::TransactionUseItemActionType::ClickBlock || action == proto::TransactionUseItemActionType::BreakBlock) {
            const auto range = RangeOf(dimension);
            if (!InReach(at.x, at.y, at.z) || at.y < range.minY || at.y > range.MaxY() ||
                !server.World(dimension).Peek({at.x >> 4, at.z >> 4}) ||
                (action == proto::TransactionUseItemActionType::ClickBlock && (use.face >= 6 ||
                    !std::isfinite(use.clickPos.x) || !std::isfinite(use.clickPos.y) || !std::isfinite(use.clickPos.z)))) {
                CorrectItemUse(use);
                return;
            }
        }
        switch (action) {
        case proto::TransactionUseItemActionType::BreakBlock:
            FinishBreaking(at.x, at.y, at.z);
            break;
        case proto::TransactionUseItemActionType::ClickBlock: {
            if (server.HookPlayerUse(*this, at.x, at.y, at.z, use.face)) {
                CorrectItemUse(use);
                break;
            }
            // First interact with the block. Sneak-use with a held item bypasses its UI.
            if (!(sneaking && !inventory.Held().Empty()) && server.UseBlock(*this, at.x, at.y, at.z)) {
                SendHeldSlot();
                break;
            }
            if (ThrowHeld()) break;
            const ItemStack& held = inventory.Held();
            const auto* item = held.Empty() ? nullptr : BlockCatalog::Instance().ItemById(held.networkId);
            const std::string n = item ? item->name : std::string();
            const bool placeable = item && BlockCatalog::Instance().PlacementBlockForItem(*item, held.meta) != BlockRegistry::kAir;
            if (placeable || (item && !FoodOf(n) && n != "minecraft:bow" && n != "minecraft:crossbow" && n != "minecraft:trident" && n != "minecraft:shield" && ArmorSlotFor(held.networkId) < 0)) {
                if (server.PlayerPlace(*this, at.x, at.y, at.z, use.face, use.clickPos.x, use.clickPos.y, use.clickPos.z)) break;
                // Plantable food can also be eaten when it cannot be planted.
                if (placeable && !FoodOf(n)) break;
            }
            if (n == "minecraft:shield") {
                shieldUp = true;
                shieldOff = inventory.offActive;
                dataDirty = true;
            } else if (!placeable && EquipHeldArmor()) {
                break;
            } else if (FoodOf(n) || n == "minecraft:bow" || n == "minecraft:crossbow" || n == "minecraft:trident") {
                if (useTicks < 0) StartUsing();
                SendHeldSlot();
            } else {
                CorrectItemUse(use);
            }
            break;
        }
        case proto::TransactionUseItemActionType::ClickAir:
            if (ThrowHeld()) break;
            if (!inventory.Held().Empty() && ItemNameOf(inventory.Held().networkId) == "minecraft:bucket") {
                if (!server.UseBucket(*this, "minecraft:bucket", false, 0, 0, 0, -1)) SendHeldSlot();
                break;
            }
            if (!inventory.Held().Empty() && ItemNameOf(inventory.Held().networkId) == "minecraft:shield") {
                shieldUp = true;
                shieldOff = inventory.offActive;
                dataDirty = true;
                break;
            }
            if (!EquipHeldArmor() && useTicks < 0) StartUsing();
            break;
        default:
            break;
        }
    }

    void Session::OnBlockMined(float hardness) {
        Exhaust(0.005f);
        if (hardness <= 0.0f || gameMode == 1)
            return;
        const ItemStack& held = inventory.Held();
        if (held.Empty())
            return;
        const std::string n = ItemNameOf(held.networkId);
        if (n.ends_with("_sword") || n.ends_with("trident") || n.ends_with("mace"))
            DamageHeld(2);
        else if (n.ends_with("_pickaxe") || n.ends_with("_axe") || n.ends_with("_shovel") || n.ends_with("_hoe") ||
                 n.ends_with("shears"))
            DamageHeld(1);
    }

    std::string Session::BlockNameAt(double x, double y, double z) const {
        ChunkManager& world = server.World(dimension);
        const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)),
                  bz = static_cast<int>(std::floor(z));
        const DimensionRange range = RangeOf(dimension);
        if (by < range.minY || by > range.MaxY() || !world.Peek({bx >> 4, bz >> 4}))
            return {};
        return BlockRegistry::Instance().Name(world.GetBlock(bx, by, bz));
    }

    void Session::StartUsing() {
        const ItemStack& held = inventory.Held();
        if (held.Empty()) {
            StopUsing();
            return;
        }
        const std::string n = ItemNameOf(held.networkId);
        useOff = inventory.offActive;
        useStackId = held.stackId;
        useMeta = held.meta;
        if (n == "minecraft:bow" || n == "minecraft:crossbow" || n == "minecraft:trident") {
            if (n == "minecraft:crossbow" && (crossbowAwaitRelease || server.TickCount() < crossbowReadyAt)) return;
            if (n != "minecraft:trident" && !ranged::Ammo(inventory, n == "minecraft:crossbow") && !Creative()) return;
            if (n == "minecraft:trident" && !Creative() && held.damage + 1 >= MaxDurability(held.networkId)) return;
            useTicks = 0;
            useSlot = inventory.selected;
            useItem = held.networkId;
            dataDirty = true;
            return;
        }
        const FoodInfo* f = FoodOf(n);
        if (!f)
            return;
        if (!f->always && food >= 20 && gameMode != 1)
            return;
        useTicks = 0;
        useSlot = inventory.selected;
        useItem = held.networkId;
        dataDirty = true;
    }

    void Session::StopUsing() {
        if (useTicks >= 0) dataDirty = true;
        useTicks = -1;
        useSlot = -1;
        useItem = 0;
        useStackId = 0;
        useMeta = 0;
    }

    void Session::ReleaseBow() {
        const int ticks = useTicks;
        StopUsing();
        if (ticks < 0)
            return;
        float charge = static_cast<float>(ticks) / 20.0f;
        charge = (charge * charge + charge * 2.0f) / 3.0f;
        if (charge < 0.1f)
            return;
        charge = std::min(charge, 1.0f);
        const ItemStack bow = inventory.Held();
        const int power = bow.Enchant(19), punch = bow.Enchant(20), flame = bow.Enchant(21), infinity = bow.Enchant(22);
        bool pickup = gameMode != 1;
        ItemStack* ammo = nullptr;
        int ammoSlot = -1;
        ammo = ranged::Ammo(inventory);
        if (ammo && ammo != &inventory.offhand) ammoSlot = static_cast<int>(ammo - inventory.main.data());
        if (!Creative() && !ammo) { SendInventory(); return; }
        if (ammo && infinity > 0 && ItemNameOf(ammo->networkId) == "minecraft:arrow" && ammo->meta == 0)
            pickup = false;
        const double yawRad = static_cast<double>(yaw) * 3.14159265358979323846 / 180.0;
        const double pitchRad = static_cast<double>(pitch) * 3.14159265358979323846 / 180.0;
        const double dirX = -std::sin(yawRad) * std::cos(pitchRad), dirY = -std::sin(pitchRad),
                     dirZ = std::cos(yawRad) * std::cos(pitchRad);
        // power 3.0 x the draw, aimed off by uncertainty_base 1 (x 0.0075), as the vanilla player_arrow.
        const double speed = 3.0 * charge;
        static std::mt19937 aimRng{std::random_device{}()};
        std::normal_distribution<double> gauss(0.0, 0.0075);
        double ax = dirX + gauss(aimRng), ay = dirY + gauss(aimRng), az = dirZ + gauss(aimRng);
        const double alen = std::max(1e-6, std::sqrt(ax * ax + ay * ay + az * az));
        ax /= alen;
        ay /= alen;
        az /= alen;
        if (Mob* arrow = server.MobsIn(dimension).SpawnProjectile(projectile::Arrow, posX + dirX * 0.5, posY - 0.1 + dirY * 0.5,
                                                       posZ + dirZ * 0.5, ax * speed, ay * speed, az * speed,
                                                       runtimeId, pickup, ammo)) {
            arrow->crit = charge >= 1.0f;
            if (power > 0)
                arrow->arrowDamage += 0.5f * static_cast<float>(power) + 0.5f;
            arrow->punch = punch;
            arrow->flame = flame > 0;
            if (ammo) {
                arrow->pickupItem = ammo->networkId;
                arrow->pickupMeta = ammo->meta;
                if (pickup) {
                    if (--ammo->count == 0) *ammo = {};
                    if (ammoSlot >= 0) SendSlot(ammoSlot);
                    else SendInventory();
                }
            }
            if (gameMode != 1) DamageHeld(1);
        } else {
            SendInventory();
            return;
        }
        for (Session* s : server.PlayersIn(dimension))
            s->PlaySound("Bow", posX, posY, posZ);
        Exhaust(0.0f);
    }

    void Session::FinishUsing() {
        HandScope hand(*this, useOff);
        ItemStack& held = inventory.HeldRef();
        if (held.Empty() || held.networkId != useItem || held.stackId != useStackId || held.meta != useMeta || inventory.selected != useSlot) {
            StopUsing();
            return;
        }
        const int16_t consumedItem = held.networkId;
        const std::string n = ItemNameOf(held.networkId);
        const FoodInfo* f = FoodOf(n);
        const uint16_t potion = held.meta;
        StopUsing();
        if (!f)
            return;
        if (server.HookItemConsume(*this, n)) {
            SendInventory();
            SendAttributes();
            return;
        }
        static std::mt19937 rng{std::random_device{}()};
        const auto chance = [&](float p) { return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < p; };
        if (gameMode != 1) {
            food = std::min(20, food + f->nutrition);
            saturation = std::min(static_cast<float>(food), saturation + f->saturation);
        }
        const std::string bare = n.substr(n.find(':') + 1);
        if (bare == "potion") {
            for (const auto& e : potions::kEffects)
                if (e.meta == potion) AddEffect(e.id, e.amplifier, e.ticks);
        } else if (bare == "golden_apple") {
            AddEffect(10, 1, 100);
            AddEffect(22, 0, 2400);
        } else if (bare == "enchanted_golden_apple" || bare == "appleEnchanted") {
            AddEffect(10, 1, 600);
            AddEffect(22, 3, 2400);
            AddEffect(11, 0, 6000);
            AddEffect(12, 0, 6000);
        } else if (bare == "chicken" && chance(0.3f)) {
            AddEffect(17, 0, 600);
        } else if (bare == "rotten_flesh" && chance(0.8f)) {
            AddEffect(17, 0, 600);
        } else if (bare == "poisonous_potato" && chance(0.6f)) {
            AddEffect(19, 0, 100);
        } else if (bare == "spider_eye") {
            AddEffect(19, 0, 100);
        } else if (bare == "pufferfish") {
            AddEffect(17, 2, 300);
            AddEffect(9, 0, 300);
            AddEffect(19, 3, 1200);
        } else if (bare == "honey_bottle") {
            RemoveEffect(19);
        } else if (bare == "milk_bucket") {
            ClearEffects();
        } else if (bare == "chorus_fruit") {
            for (int attempt = 0; attempt < 16; attempt++) {
                const double tx = posX + std::uniform_real_distribution<double>(-8, 8)(rng);
                const double tz = posZ + std::uniform_real_distribution<double>(-8, 8)(rng);
                const double feet = posY - 1.62;
                for (int dy = 8; dy >= -8; dy--) {
                    const double ty = std::floor(feet) + dy;
                    const std::string below = BlockNameAt(tx, ty - 1, tz);
                    if (below.empty() || !BlockSolid(BlockRegistry::Instance().Find(below)))
                        continue;
                    if (BlockSolid(server.World(dimension).GetBlock(static_cast<int>(std::floor(tx)), static_cast<int>(ty),
                                                                    static_cast<int>(std::floor(tz)))) ||
                        BlockSolid(server.World(dimension).GetBlock(static_cast<int>(std::floor(tx)), static_cast<int>(ty) + 1,
                                                                    static_cast<int>(std::floor(tz)))))
                        continue;
                    Teleport(std::floor(tx) + 0.5, ty + 1.62, std::floor(tz) + 0.5);
                    fallDistance = 0;
                    attempt = 16;
                    break;
                }
            }
        }
        if (gameMode != 1) {
            inventory.TakeHeld(1);
            if (f->leftover) {
                const CatalogItem* rest = BlockCatalog::Instance().ItemByName(f->leftover);
                if (rest) {
                    if (held.Empty())
                        held = inventory.MakeStack(rest->networkId, 1);
                    else if (inventory.Give(rest->networkId, 1) > 0) {
                        ItemStack spill;
                        spill.networkId = rest->networkId;
                        spill.count = 1;
                        server.DropFromPlayer(*this, spill);
                    }
                }
            }
            SendInventory();
        }
        for (Session* s : server.PlayersIn(dimension)) {
            s->MobEvent(runtimeId, 57, static_cast<int>(static_cast<uint32_t>(static_cast<uint16_t>(consumedItem)) << 16));
            s->PlaySound("Burp", posX, posY, posZ);
        }
        attributesDirty = true;
    }

    void Session::FinishCrossbowLoad(bool heldInput) {
        HandScope hand(*this, useOff);
        const int ticks = useTicks;
        const auto& bow = inventory.Held();
        const bool ready = ticks >= ranged::ChargeTicks(bow) && inventory.selected == useSlot &&
            bow.networkId == useItem && bow.stackId == useStackId && bow.meta == useMeta;
        StopUsing();
        if (!ready || !ranged::Load(inventory, Creative())) { SendInventory(); return; }
        crossbowAwaitRelease = heldInput;
        crossbowReadyAt = server.TickCount() + 2;
        SendInventory();
        PlaySoundTo("item.crossbow.loading.end", posX, posY, posZ, 1.0f, 1.0f);
    }

    bool Session::FireCrossbow() {
        auto& bow = inventory.HeldRef();
        auto loaded = ranged::Loaded(bow);
        if (!loaded) return false;
        if (crossbowAwaitRelease || server.TickCount() < crossbowReadyAt || useTicks >= 0) {
            SendHeldSlot(); return true;
        }
        const int shots = ranged::Shots(bow);
        const bool rocket = ranged::IsRocket(*loaded);
        const double pr = pitch * 3.14159265358979323846 / 180.0;
        int spawned = 0;
        for (int i = 0; i < shots; ++i) {
            const double yr = (yaw + (i == 1 ? -10.0 : i == 2 ? 10.0 : 0.0)) * 3.14159265358979323846 / 180.0;
            const double x = -std::sin(yr)*std::cos(pr), y = -std::sin(pr), z = std::cos(yr)*std::cos(pr);
            const double speed = rocket ? 1.6 : 3.15;
            auto* shot = server.MobsIn(dimension).SpawnProjectile(rocket ? projectile::Firework : projectile::Arrow, posX+x*0.5, posY-0.1+y*0.5,
                posZ+z*0.5, x*speed, y*speed, z*speed, runtimeId, !rocket && !Creative() && i == 0, &*loaded);
            if (!shot) continue;
            ++spawned;
            shot->pickupItem = loaded->networkId;
            shot->pickupMeta = loaded->meta;
            if (!rocket) { shot->pierceRemaining = ranged::Piercing(bow); shot->fixedDamage = 9.0f; }
        }
        if (!spawned) { SendHeldSlot(); return true; }
        ranged::StoreCharge(bow, nullptr);
        bow.stackId = inventory.NewStackId();
        DamageHeld(rocket ? spawned*3 : spawned);
        SendInventory();
        crossbowReadyAt = server.TickCount() + 2;
        for (auto* s : server.PlayersIn(dimension)) s->PlaySoundTo("item.crossbow.shoot", posX, posY, posZ, 1.0f, 1.0f);
        return true;
    }

    void Session::ReleaseTrident() {
        const int ticks = useTicks;
        StopUsing();
        auto& held = inventory.HeldRef();
        if (ticks < 10 || held.Empty() || ItemNameOf(held.networkId) != "minecraft:trident" ||
            (!Creative() && held.damage + 1 >= MaxDurability(held.networkId))) { SendHeldSlot(); return; }
        const double yr = yaw * 3.14159265358979323846 / 180.0, pr = pitch * 3.14159265358979323846 / 180.0;
        const double x = -std::sin(yr)*std::cos(pr), y = -std::sin(pr), z = std::cos(yr)*std::cos(pr);
        const int rip = std::clamp(held.Enchant(30), 0, 3);
        if (rip > 0) {
            const bool wet = server.WetAt(dimension,posX,posY-1.5,posY,posZ);
            if (!wet) { SendHeldSlot(); return; }
            const double speed = 1.5 + 0.5*rip;
            SetVelocity(x*speed, y*speed + (onGround ? 0.2 : 0.0), z*speed);
            DamageHeld(1);
            return;
        }
        auto* shot = server.MobsIn(dimension).SpawnProjectile(projectile::Trident, posX+x*0.5, posY-0.1+y*0.5,
            posZ+z*0.5, x*projectile_rules::TridentPower, y*projectile_rules::TridentPower, z*projectile_rules::TridentPower, runtimeId, !Creative());
        if (!shot) { SendHeldSlot(); return; }
        auto item = std::make_shared<ItemStack>(held);
        item->count = 1;
        item->stackId = 0;
        if (!Creative()) {
            static thread_local std::mt19937 rng{std::random_device{}()};
            item->damage = static_cast<uint16_t>(item->damage + durability::Loss(*item, 1, false, rng));
        }
        shot->carriedItem = std::move(item);
        shot->projectileOwner = StorageId();
        shot->fixedDamage = 8.0f;
        shot->loyalty = std::clamp(held.Enchant(31), 0, 3);
        shot->impaling = std::clamp(held.Enchant(29), 0, 5);
        if (!Creative()) held = {};
        SendInventory();
        for (auto* s : server.PlayersIn(dimension)) s->PlaySoundTo("item.trident.throw", posX,posY,posZ,1.0f,1.0f);
    }

    // Snowballs, eggs, ender pearls and bottles o' enchanting fly from the eyes the way the player looks.
    bool Session::ThrowHeld() {
        const ItemStack& held = inventory.Held();
        if (held.Empty())
            return false;
        const std::string n = ItemNameOf(held.networkId);
        if (n == "minecraft:crossbow" && FireCrossbow()) return true;
        if (n == "minecraft:fishing_rod")
            return fishing::UseRod(server, *this);
        int type = -1;
        double speed = 1.5;
        float aimPitch = pitch;
        if (n == "minecraft:snowball")
            type = projectile::Snowball;
        else if (n == "minecraft:egg" || n == "minecraft:blue_egg" || n == "minecraft:brown_egg")
            type = projectile::Egg;
        else if (n == "minecraft:ender_pearl")
            type = projectile::EnderPearl;
        else if (n == "minecraft:experience_bottle") {
            type = projectile::XpBottle;
            speed = 0.5;
            aimPitch -= 20.0f;
        }
        else if (n == "minecraft:wind_charge") { type = projectile::WindCharge; speed = projectile_rules::WindPower; }
        else if (n == "minecraft:splash_potion" || n == "minecraft:lingering_potion") { type = n == "minecraft:splash_potion" ? projectile::SplashPotion : projectile::LingeringPotion; speed = 0.5; aimPitch -= 20.0f; }
        if (type < 0)
            return false;
        const auto now = server.TickCount();
        if ((type == projectile::EnderPearl && now < pearlReadyAt) || (type == projectile::WindCharge && now < windReadyAt)) {
            SendHeldSlot();
            return true;
        }
        const double yawRad = static_cast<double>(yaw) * 3.14159265358979323846 / 180.0;
        const double pitchRad = static_cast<double>(aimPitch) * 3.14159265358979323846 / 180.0;
        const double dirX = -std::sin(yawRad) * std::cos(pitchRad), dirY = -std::sin(pitchRad),
                     dirZ = std::cos(yawRad) * std::cos(pitchRad);
        auto* shot = server.MobsIn(dimension).SpawnProjectile(type, posX + dirX * 0.3, posY - 0.1 + dirY * 0.3,
                posZ + dirZ * 0.3, dirX * speed, dirY * speed, dirZ * speed, runtimeId, false, (type==projectile::SplashPotion || type==projectile::LingeringPotion) ? &held : nullptr);
        if (!shot) {
            SendHeldSlot();
            return true;
        }
        if (type == projectile::SplashPotion || type == projectile::LingeringPotion) shot->pickupMeta = held.meta;
        if (type == projectile::EnderPearl || type == projectile::WindCharge) {
            const bool wind = type == projectile::WindCharge;
            const int duration = wind ? 10 : 20;
            (wind ? windReadyAt : pearlReadyAt) = now + duration;
            proto::ClientStartItemCooldownPacket cooldown;
            cooldown.category = wind ? "wind_charge" : "ender_pearl";
            cooldown.duration = duration;
            Send(cooldown);
        }
        for (Session* s : server.PlayersIn(dimension))
            s->PlaySound("Throw", posX, posY, posZ);
        if (gameMode != 1) {
            inventory.TakeHeld(1);
            SendHeldSlot();
        }
        lastActive = std::chrono::steady_clock::now();
        return true;
    }
}
